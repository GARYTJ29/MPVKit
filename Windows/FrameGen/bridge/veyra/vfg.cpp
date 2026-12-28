// SPDX-License-Identifier: GPL-3.0-only
// See vfg.h.
#include "vfg.h"

#include "log.h"

#include <ffnvcodec/dynlink_cuda.h>

#include <array>
#include <cstring>
#include <filesystem>
#include <format>
#include <vector>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
namespace vlog = ::veyra::log;

namespace sfg::veyra_port {
namespace {

constexpr int kMaxOutputs = 5;  // 6x, as for DLSS-G
// Load order matters: each one is a dependency of a later one.
constexpr const wchar_t* kRuntimeFiles[] = {L"cudart64_12.dll", L"NVCVImage.dll", L"nvngxruntime.dll",
                                            L"NVVideoEffects.dll", L"nvVFXVideoFrameGeneration.dll"};

HMODULE load(const fs::path& path)
{
    const HMODULE dll = LoadLibraryExW(path.c_str(), nullptr,
                                       LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll)
        vlog::error("vfg", std::format("cannot load {} (Win32 {})", path.filename().string(), GetLastError()));
    return dll;
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    return b;
}

}  // namespace

struct VfgBackend::Impl {
    // Signatures from the public C API (nvVideoEffects.h, nvCVImage.h). The
    // image descriptors stay opaque: the SDK allocates them.
    int(__cdecl* create)(const char*, void**) = nullptr;
    void(__cdecl* destroy)(void*) = nullptr;
    int(__cdecl* setU32)(void*, const char*, unsigned) = nullptr;
    int(__cdecl* setImage)(void*, const char*, void*) = nullptr;
    int(__cdecl* setStream)(void*, const char*, CUstream) = nullptr;
    int(__cdecl* loadEffect)(void*) = nullptr;
    int(__cdecl* run)(void*, int) = nullptr;
    int(__cdecl* imageCreate)(unsigned, unsigned, int, int, unsigned, unsigned, unsigned, void**) = nullptr;
    void(__cdecl* imageDealloc)(void*) = nullptr;
    void(__cdecl* imageDestroy)(void*) = nullptr;
    int(__cdecl* imageInit)(void*, unsigned, unsigned, int, void*, int, int, unsigned, unsigned) = nullptr;
    int(__cdecl* fromD3D)(DXGI_FORMAT, int*, int*, unsigned char*) = nullptr;
    const char*(__cdecl* errorString)(int) = nullptr;

#define CU_FN(name) t##name* name##Fn = nullptr
    CU_FN(cuInit);
    CU_FN(cuDeviceGetCount);
    CU_FN(cuDeviceGet);
    CU_FN(cuDeviceGetLuid);
    CU_FN(cuDeviceGetAttribute);
    CU_FN(cuCtxPushCurrent_v2);
    CU_FN(cuCtxPopCurrent_v2);
    CU_FN(cuCtxCreate_v2);
    CU_FN(cuCtxDestroy_v2);
    CU_FN(cuStreamCreate);
    CU_FN(cuStreamDestroy_v2);
    CU_FN(cuStreamSynchronize);
    CU_FN(cuStreamQuery);
    CU_FN(cuImportExternalMemory);
    CU_FN(cuDestroyExternalMemory);
    CU_FN(cuExternalMemoryGetMappedBuffer);
    CU_FN(cuMemFree_v2);
    CU_FN(cuImportExternalSemaphore);
    CU_FN(cuDestroyExternalSemaphore);
    CU_FN(cuWaitExternalSemaphoresAsync);
    CU_FN(cuSignalExternalSemaphoresAsync);
    CU_FN(cuGetErrorName);
#undef CU_FN

    struct Buffer {
        ComPtr<ID3D12Resource> resource;
        CUexternalMemory memory = nullptr;
        CUdeviceptr pointer = 0;
        void* image = nullptr;
    };
    std::array<Buffer, 2> inputs;
    std::array<Buffer, kMaxOutputs> outputs;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12Fence> producer, completion;
    CUexternalSemaphore producerSem = nullptr, completionSem = nullptr;
    CUcontext context = nullptr;
    CUstream stream = nullptr;
    void* effect = nullptr;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    uint64_t bytes = 0, value = 0;
    uint32_t width = 0, height = 0;
    int multiplier = 2;
    bool failed = false;
    HANDLE drained = nullptr;
    std::string reason;

    struct Current {
        Impl& p;
        bool active;
        explicit Current(Impl& i) : p(i), active(p.cu(p.cuCtxPushCurrent_v2Fn(p.context), "cuCtxPushCurrent")) {}
        ~Current()
        {
            CUcontext previous = nullptr;
            if (active)
                p.cuCtxPopCurrent_v2Fn(&previous);
        }
    };

    bool cu(CUresult code, const char* what)
    {
        if (code == CUDA_SUCCESS)
            return true;
        const char* name = nullptr;
        if (cuGetErrorNameFn)
            cuGetErrorNameFn(code, &name);
        vlog::error("vfg", std::format("{} failed: {} ({})", what, name ? name : "?", int(code)));
        return false;
    }
    bool cv(int code, const char* what)
    {
        if (code == 0)
            return true;
        vlog::error("vfg", std::format("{} failed: {} ({})", what, errorString ? errorString(code) : "?", code));
        return false;
    }
    bool hr(HRESULT code, const char* what)
    {
        if (SUCCEEDED(code))
            return true;
        vlog::error("vfg", std::format("{} failed 0x{:08X}", what, unsigned(code)));
        return false;
    }
    bool fail(std::string why)
    {
        reason = std::move(why);
        return false;
    }

    bool bindCuda();
    bool createContext();
    bool bindSdk(const fs::path& dir);
    bool makeBuffer(Buffer& b, int pixelFormat, int componentType, unsigned layout);
    bool importFence(ID3D12Fence* fence, CUexternalSemaphore& sem);
    void releaseBuffer(Buffer& b);
    bool submit(unsigned parity);
};

bool VfgBackend::Impl::bindCuda()
{
    const HMODULE driver = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!driver)
        return fail("the NVIDIA driver has no CUDA support");
    bool ok = true;
    const auto bind = [&](auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(driver, name));
        ok = ok && fn;
    };
#define BIND(name) bind(name##Fn, #name)
    BIND(cuInit);
    BIND(cuDeviceGetCount);
    BIND(cuDeviceGet);
    BIND(cuDeviceGetLuid);
    BIND(cuDeviceGetAttribute);
    BIND(cuCtxPushCurrent_v2);
    BIND(cuCtxPopCurrent_v2);
    BIND(cuCtxCreate_v2);
    BIND(cuCtxDestroy_v2);
    BIND(cuStreamCreate);
    BIND(cuStreamDestroy_v2);
    BIND(cuStreamSynchronize);
    BIND(cuStreamQuery);
    BIND(cuImportExternalMemory);
    BIND(cuDestroyExternalMemory);
    BIND(cuExternalMemoryGetMappedBuffer);
    BIND(cuMemFree_v2);
    BIND(cuImportExternalSemaphore);
    BIND(cuDestroyExternalSemaphore);
    BIND(cuWaitExternalSemaphoresAsync);
    BIND(cuSignalExternalSemaphoresAsync);
    BIND(cuGetErrorName);
#undef BIND
    return ok || fail("the NVIDIA driver is too old for VFG");
}

bool VfgBackend::Impl::createContext()
{
    int count = 0;
    if (!cu(cuInitFn(0), "cuInit") || !cu(cuDeviceGetCountFn(&count), "cuDeviceGetCount"))
        return fail("CUDA could not start");
    const LUID want = device->GetAdapterLuid();
    for (int i = 0; i < count; ++i) {
        CUdevice dev = 0;
        LUID luid{};
        unsigned node = 0;
        if (cuDeviceGetFn(&dev, i) != CUDA_SUCCESS ||
            cuDeviceGetLuidFn(reinterpret_cast<char*>(&luid), &node, dev) != CUDA_SUCCESS ||
            std::memcmp(&luid, &want, sizeof(luid)) != 0)
            continue;
        int major = 0, minor = 0;
        cuDeviceGetAttributeFn(&major, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR, dev);
        cuDeviceGetAttributeFn(&minor, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR, dev);
        vlog::info("vfg", std::format("compute capability {}.{}", major, minor));
        // Ada is 8.9, Blackwell 10.x and up.
        if (major < 8 || (major == 8 && minor < 9))
            return fail("VFG needs an RTX 40 or 50 series GPU");
        // A context of its own: a CUDA fault in here then can't take NGX's
        // work on the primary context down with it (Veyra #145, #517).
        if (!cu(cuCtxCreate_v2Fn(&context, 0, dev), "cuCtxCreate"))
            return fail("CUDA context could not be created");
        CUcontext popped = nullptr;
        cuCtxPopCurrent_v2Fn(&popped);
        return true;
    }
    return fail("no CUDA device matches the display GPU");
}

bool VfgBackend::Impl::bindSdk(const fs::path& dir)
{
    // Never freed: unloading and reloading NVIDIA's runtimes in one process is
    // not safe, and toggling the filter would do that.
    HMODULE core = nullptr, image = nullptr;
    for (const wchar_t* name : kRuntimeFiles) {
        const HMODULE dll = load(dir / name);
        if (!dll)
            return fail(std::format("{} could not be loaded", fs::path(name).string()));
        if (std::wcscmp(name, L"NVVideoEffects.dll") == 0)
            core = dll;
        if (std::wcscmp(name, L"NVCVImage.dll") == 0)
            image = dll;
    }
    bool ok = true;
    const auto bind = [&](HMODULE dll, auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(dll, name));
        ok = ok && fn;
    };
    bind(core, create, "NvVFX_CreateEffect");
    bind(core, destroy, "NvVFX_DestroyEffect");
    bind(core, setU32, "NvVFX_SetU32");
    bind(core, setImage, "NvVFX_SetImage");
    bind(core, setStream, "NvVFX_SetCudaStream");
    bind(core, loadEffect, "NvVFX_Load");
    bind(core, run, "NvVFX_Run");
    bind(image, imageCreate, "NvCVImage_Create");
    bind(image, imageDealloc, "NvCVImage_Dealloc");
    bind(image, imageDestroy, "NvCVImage_Destroy");
    bind(image, imageInit, "NvCVImage_Init");
    bind(image, fromD3D, "NvCVImage_FromD3DFormat");
    bind(image, errorString, "NvCV_GetErrorStringFromCode");
    return ok || fail("the VFG runtime is not a supported version");
}

bool VfgBackend::Impl::makeBuffer(Buffer& b, int pixelFormat, int componentType, unsigned layout)
{
    D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = bytes;
    rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    HANDLE handle = nullptr;
    if (!hr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                            IID_PPV_ARGS(&b.resource)), "shared buffer") ||
        !hr(device->CreateSharedHandle(b.resource.Get(), nullptr, GENERIC_ALL, nullptr, &handle), "buffer handle"))
        return false;
    CUDA_EXTERNAL_MEMORY_HANDLE_DESC md{};
    md.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE;
    md.handle.win32.handle = handle;
    md.size = device->GetResourceAllocationInfo(0, 1, &rd).SizeInBytes;
    md.flags = 1;  // CUDA_EXTERNAL_MEMORY_DEDICATED
    const CUresult imported = cuImportExternalMemoryFn(&b.memory, &md);
    CloseHandle(handle);
    CUDA_EXTERNAL_MEMORY_BUFFER_DESC mapped{};
    mapped.size = bytes;
    if (!cu(imported, "cuImportExternalMemory") ||
        !cu(cuExternalMemoryGetMappedBufferFn(&b.pointer, b.memory, &mapped), "cuExternalMemoryGetMappedBuffer"))
        return false;
    // The SDK allocates the descriptor; its 1x1 pixel is swapped for our buffer.
    if (!cv(imageCreate(1, 1, pixelFormat, componentType, layout, 0, 1, &b.image), "NvCVImage_Create"))
        return false;
    imageDealloc(b.image);
    return cv(imageInit(b.image, width, height, int(footprint.Footprint.RowPitch), reinterpret_cast<void*>(b.pointer),
                        pixelFormat, componentType, layout, 1), "NvCVImage_Init");
}

bool VfgBackend::Impl::importFence(ID3D12Fence* fence, CUexternalSemaphore& sem)
{
    HANDLE handle = nullptr;
    if (!hr(device->CreateSharedHandle(fence, nullptr, GENERIC_ALL, nullptr, &handle), "fence handle"))
        return false;
    CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC sd{};
    sd.type = CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE;
    sd.handle.win32.handle = handle;
    const CUresult r = cuImportExternalSemaphoreFn(&sem, &sd);
    CloseHandle(handle);
    return cu(r, "cuImportExternalSemaphore");
}

void VfgBackend::Impl::releaseBuffer(Buffer& b)
{
    if (b.image)
        imageDestroy(b.image);
    if (b.pointer)
        cuMemFree_v2Fn(b.pointer);
    if (b.memory)
        cuDestroyExternalMemoryFn(b.memory);
    b = {};
}

VfgBackend::VfgBackend() : impl_(std::make_unique<Impl>()) {}

VfgBackend::~VfgBackend()
{
    Impl& p = *impl_;
    if (p.context) {
        {
            Impl::Current current(p);
            if (current.active) {
                if (p.stream)
                    p.cuStreamSynchronizeFn(p.stream);
                if (p.effect)
                    p.destroy(p.effect);
                for (auto& b : p.outputs)
                    p.releaseBuffer(b);
                for (auto& b : p.inputs)
                    p.releaseBuffer(b);
                if (p.completionSem)
                    p.cuDestroyExternalSemaphoreFn(p.completionSem);
                if (p.producerSem)
                    p.cuDestroyExternalSemaphoreFn(p.producerSem);
                if (p.stream)
                    p.cuStreamDestroy_v2Fn(p.stream);
            }
        }
        p.cuCtxDestroy_v2Fn(p.context);
    }
    if (p.drained)
        CloseHandle(p.drained);
}

bool VfgBackend::runtimePresent(const std::wstring& dir)
{
    std::error_code ec;
    for (const wchar_t* name : kRuntimeFiles)
        if (!fs::is_regular_file(fs::path(dir) / name, ec))
            return false;
    return true;
}

const std::string& VfgBackend::reason() const { return impl_->reason; }

bool VfgBackend::initialize(ID3D12Device* device, const std::wstring& runtimeDir, uint32_t width, uint32_t height,
                            DXGI_FORMAT format, int multiplier, Quality quality)
{
    Impl& p = *impl_;
    p.device = device;
    p.width = width;
    p.height = height;
    p.multiplier = multiplier;
    if (!p.bindCuda() || !p.createContext())
        return false;
    Impl::Current current(p);
    if (!current.active || !p.cu(p.cuStreamCreateFn(&p.stream, 1 /* CU_STREAM_NON_BLOCKING */), "cuStreamCreate"))
        return p.fail("CUDA stream could not be created");
    if (!p.bindSdk(runtimeDir))
        return false;

    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = width;
    td.Height = height;
    td.DepthOrArraySize = td.MipLevels = 1;
    td.Format = format;
    td.SampleDesc.Count = 1;
    device->GetCopyableFootprints(&td, 0, 1, 0, &p.footprint, nullptr, nullptr, nullptr);
    p.bytes = uint64_t(p.footprint.Footprint.RowPitch) * height;

    // The SDK's format helper rejects packed 10-bit; the API takes it as
    // pixel format 13 (RGB10A2) with component type 11 (P32), interleaved.
    int pixelFormat = 13, componentType = 11;
    unsigned char layout = 0;
    if (format != DXGI_FORMAT_R10G10B10A2_UNORM &&
        !p.cv(p.fromD3D(format, &pixelFormat, &componentType, &layout), "NvCVImage_FromD3DFormat"))
        return p.fail("unsupported frame format");
    bool ok = true;
    for (auto& b : p.inputs)
        ok = ok && p.makeBuffer(b, pixelFormat, componentType, layout);
    for (int i = 0; i < multiplier - 1; ++i)
        ok = ok && p.makeBuffer(p.outputs[size_t(i)], pixelFormat, componentType, layout);
    ok = ok && p.hr(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&p.producer)), "producer fence") &&
         p.hr(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&p.completion)), "completion fence") &&
         p.importFence(p.producer.Get(), p.producerSem) && p.importFence(p.completion.Get(), p.completionSem) &&
         (p.drained = CreateEventW(nullptr, FALSE, FALSE, nullptr)) != nullptr;
    if (!ok)
        return p.fail("GPU memory could not be shared with CUDA");

    // The SDK's own cut detection makes every Run wait on the GPU; SceneCut
    // does that job for both backends.
    ok = p.cv(p.create("VideoFrameGeneration", &p.effect), "NvVFX_CreateEffect") &&
         p.cv(p.setStream(p.effect, "CudaStream", p.stream), "CudaStream") &&
         p.cv(p.setU32(p.effect, "InputWidth", width), "InputWidth") &&
         p.cv(p.setU32(p.effect, "InputHeight", height), "InputHeight") &&
         p.cv(p.setU32(p.effect, "Mode", unsigned(quality)), "Mode") &&
         p.cv(p.setU32(p.effect, "AutomaticShotChangeDetectionEnabled", 0), "AutomaticShotChangeDetectionEnabled") &&
         p.cv(p.setImage(p.effect, "SrcImage0", p.inputs[0].image), "SrcImage0") &&
         p.cv(p.setImage(p.effect, "SrcImage1", p.inputs[1].image), "SrcImage1") &&
         p.cv(p.loadEffect(p.effect), "NvVFX_Load") &&
         p.cv(p.setImage(p.effect, "DstImage0", p.outputs[0].image), "DstImage0") &&
         p.cv(p.setU32(p.effect, "FrameMultiplier", unsigned(multiplier)), "FrameMultiplier");
    return ok || p.fail("the VFG model could not be loaded (not enough GPU memory, or an old driver)");
}

void VfgBackend::recordCapture(ID3D12GraphicsCommandList* list, ID3D12Resource* frame, unsigned parity)
{
    ID3D12Resource* buffer = impl_->inputs[parity].resource.Get();
    auto b = transition(buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION src{frame, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    D3D12_TEXTURE_COPY_LOCATION dst{buffer, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    dst.PlacedFootprint = impl_->footprint;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    b = transition(buffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    list->ResourceBarrier(1, &b);
}

bool VfgBackend::Impl::submit(unsigned parity)
{
    // The pair may only be rebound once the previous pair's asynchronous Run
    // has finished. At video rates it is long done.
    if (completion->GetCompletedValue() < value - 1) {
        if (FAILED(completion->SetEventOnCompletion(value - 1, drained)) ||
            WaitForSingleObject(drained, 2000) != WAIT_OBJECT_0)
            return false;
    }
    Current current(*this);
    CUDA_EXTERNAL_SEMAPHORE_WAIT_PARAMS wait{};
    wait.params.fence.value = value;
    if (!current.active ||
        !cu(cuWaitExternalSemaphoresAsyncFn(&producerSem, &wait, 1, stream), "cuWaitExternalSemaphoresAsync"))
        return false;
    // Both inputs are rebound for each new pair, even though the pointers
    // repeat, and only then: rebinding per output would start a new pair.
    bool ok = cv(setImage(effect, "SrcImage0", inputs[1 - parity].image), "SrcImage0") &&
              cv(setImage(effect, "SrcImage1", inputs[parity].image), "SrcImage1") &&
              cv(setU32(effect, "ShotChange", 0), "ShotChange");
    for (int sub = 1; sub < multiplier && ok; ++sub)
        ok = cv(setImage(effect, "DstImage0", outputs[size_t(sub - 1)].image), "DstImage0") &&
             cv(setU32(effect, "FrameIndex", unsigned(sub)), "FrameIndex") && cv(run(effect, 1), "NvVFX_Run");
    CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS signal{};
    signal.params.fence.value = value;
    if (ok && cu(cuSignalExternalSemaphoresAsyncFn(&completionSem, &signal, 1, stream), "cuSignalExternalSemaphoresAsync"))
        return true;
    cuStreamSynchronizeFn(stream);
    return false;
}

bool VfgBackend::generate(ID3D12CommandQueue* queue, unsigned parity)
{
    Impl& p = *impl_;
    if (p.failed)
        return false;
    ++p.value;
    // The D3D12 wait is only queued once CUDA has accepted the work, so a
    // rejected Run can't leave the queue waiting forever.
    if (FAILED(queue->Signal(p.producer.Get(), p.value)) || !p.submit(parity) ||
        FAILED(queue->Wait(p.completion.Get(), p.value))) {
        p.failed = true;
        return false;
    }
    return true;
}

void VfgBackend::recordOutput(ID3D12GraphicsCommandList* list, ID3D12Resource* frame, int sub)
{
    ID3D12Resource* buffer = impl_->outputs[size_t(sub - 1)].resource.Get();
    auto b = transition(buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION src{buffer, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    src.PlacedFootprint = impl_->footprint;
    D3D12_TEXTURE_COPY_LOCATION dst{frame, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    b = transition(buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    list->ResourceBarrier(1, &b);
}

bool VfgBackend::healthy()
{
    Impl& p = *impl_;
    if (!p.failed) {
        Impl::Current current(p);
        const CUresult r = current.active ? p.cuStreamQueryFn(p.stream) : CUresult(201) /* CUDA_ERROR_INVALID_CONTEXT */;
        if (r == CUDA_SUCCESS || r == CUDA_ERROR_NOT_READY)
            return true;
        p.cu(r, "asynchronous VFG run");
        p.failed = true;
    }
    if (p.completion->GetCompletedValue() < p.value)
        p.completion->Signal(p.value);
    return false;
}

}  // namespace sfg::veyra_port
