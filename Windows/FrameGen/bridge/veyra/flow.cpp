// SPDX-License-Identifier: GPL-3.0-only
// See flow.h. Thresholds are Veyra's (EnhanceGraph.cpp, 2.2.7).
#include "flow.h"

#include <bit>

namespace sfg::veyra_port {

using namespace ::veyra::pipeline;

namespace {

constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr auto kCommon = D3D12_RESOURCE_STATE_COMMON;

float bits(uint32_t v) { return std::bit_cast<float>(v); }

void dispatch(ID3D12GraphicsCommandList* list, uint32_t w, uint32_t h) { list->Dispatch((w + 15) / 16, (h + 15) / 16, 1); }

}  // namespace

FlowEstimator::~FlowEstimator()
{
    // NVOF wants its resources unregistered, then released, then the session destroyed.
    if (nvof_.initialized()) {
        ::veyra::ngx::Status st{};
        nvof_.unregisterAll(st);
    }
    for (auto& r : input_)
        r.Reset();
    raw_.Reset();
    cost_.Reset();
    reverse_.Reset();
    reverseCost_.Reset();
    nvof_.shutdown();
}

bool FlowEstimator::initialize(ID3D12Device* device, ID3D12Fence* frameFence, uint32_t width, uint32_t height,
                               ID3D12Resource* const (&real)[2], DescriptorStager& stager)
{
    width_ = width;
    height_ = height;
    real_[0] = real[0];
    real_[1] = real[1];
    // Above 1080p the flow runs at half size: a quarter of the work, and the
    // same share of the picture per vector as 1080p at full size.
    const uint32_t divide = width > 2048 || height > 1200 ? 2 : 1;
    flowW_ = (width + divide - 1) / divide;
    flowH_ = (height + divide - 1) / divide;

    ::veyra::ngx::Status st{};
    if (!nvof_.prepare(device, flowW_, flowH_, grid_, st, false))
        return false;
    gridW_ = nvof_.gridWidth();
    gridH_ = nvof_.gridHeight();

    for (auto& r : input_)
        r = makeTexture(device, flowW_, flowH_, DXGI_FORMAT_B8G8R8A8_UNORM, true);
    raw_ = makeTexture(device, gridW_, gridH_, DXGI_FORMAT_R16G16_SINT, false);
    cost_ = makeTexture(device, gridW_, gridH_, DXGI_FORMAT_R8_UINT, false);
    reverse_ = makeTexture(device, gridW_, gridH_, DXGI_FORMAT_R16G16_SINT, false);
    reverseCost_ = makeTexture(device, gridW_, gridH_, DXGI_FORMAT_R8_UINT, false);
    refined_ = makeTexture(device, flowW_, flowH_, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    filled_ = makeTexture(device, flowW_, flowH_, DXGI_FORMAT_R16G16_FLOAT, true);
    motion_ = makeTexture(device, width_, height_, DXGI_FORMAT_R16G16_FLOAT, true);
    if (!input_[0] || !input_[1] || !raw_ || !cost_ || !reverse_ || !reverseCost_ || !refined_ || !filled_ || !motion_ ||
        FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&done_))))
        return false;

    ::veyra::ngx::NvOfSession::Desc d{};
    d.width = flowW_;
    d.height = flowH_;
    d.inFence = frameFence;
    d.outFence = done_.Get();
    d.gridSize = grid_;
    d.reverseFlow = reverse_.Get();
    d.reverseCost = reverseCost_.Get();
    if (!nvof_.initialize(device, input_[0].Get(), input_[1].Get(), raw_.Get(), cost_.Get(), d, st))
        return false;

    std::vector<uint8_t> cs;
    const auto build = [&](ComputePass& pass, const char* name, UINT tables, UINT srvs, bool samplers = false) {
        return pass.loadShader(name, cs) && pass.create(device, cs, tables * (srvs + 1), srvs, 1, 8, 0, samplers);
    };
    if (!build(inputPass_, "FlowInput.dxil", 2, 1, true) || !build(refinePass_, "FlowRefine.dxil", 2, 5) ||
        !build(fillPass_, "FlowFill.dxil", 2, 3) || !build(adaptPass_, "FlowAdapt.dxil", 1, 1))
        return false;

    const auto srv = [&](const ComputePass& pass, UINT slot, ID3D12Resource* r, DXGI_FORMAT nullFormat = DXGI_FORMAT_R16G16_SINT) {
        if (r) {
            stager.stageSrv(r, nullptr, pass.heap.Get(), slot);
            return;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC vd{};
        vd.Format = nullFormat;
        vd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        vd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        vd.Texture2D.MipLevels = 1;
        stager.stageSrv(nullptr, &vd, pass.heap.Get(), slot);
    };
    const auto uav = [&](const ComputePass& pass, UINT slot, ID3D12Resource* r) {
        makeUav(device, r, r->GetDesc().Format, cpuHandleOf(pass, slot));
    };
    for (unsigned p = 0; p < 2; ++p) {
        srv(inputPass_, p * 2, real[p]);
        uav(inputPass_, p * 2 + 1, input_[p].Get());

        const UINT r = p * 6;
        srv(refinePass_, r + 0, raw_.Get());
        srv(refinePass_, r + 1, input_[1 - p].Get());
        srv(refinePass_, r + 2, input_[p].Get());
        srv(refinePass_, r + 3, reverse_.Get());
        srv(refinePass_, r + 4, nullptr, DXGI_FORMAT_R32_UINT);  // FidelityFX scene changes: unused with NVOF
        uav(refinePass_, r + 5, refined_.Get());

        const UINT f = p * 4;
        srv(fillPass_, f + 0, refined_.Get());
        srv(fillPass_, f + 1, input_[p].Get());
        srv(fillPass_, f + 2, nullptr, DXGI_FORMAT_R32_FLOAT);  // FlowClaim: unused with NVOF
        uav(fillPass_, f + 3, filled_.Get());
    }
    srv(adaptPass_, 0, filled_.Get());
    uav(adaptPass_, 1, motion_.Get());
    return true;
}

void FlowEstimator::recordInput(ID3D12GraphicsCommandList* list, StateTracker& tracker, unsigned parity)
{
    tracker.queueTransition(list, real_[parity], kRead);
    tracker.queueTransition(list, input_[parity].Get(), kWrite);
    tracker.flushBarriers(list);
    const float c[8] = {bits(flowW_), bits(flowH_)};
    inputPass_.bind(list, c, gpuHandleOf(inputPass_, parity * 2).ptr, gpuHandleOf(inputPass_, parity * 2 + 1).ptr);
    dispatch(list, flowW_, flowH_);
    tracker.queueTransition(list, input_[parity].Get(), kCommon);
    tracker.queueTransition(list, real_[parity], kCommon);
    tracker.flushBarriers(list);
}

bool FlowEstimator::execute(ID3D12CommandQueue* queue, uint64_t ready, unsigned parity)
{
    ::veyra::ngx::Status st{};
    // The session treats input 1 as current; parity 0 means input 0 is.
    if (!nvof_.execute(ready, st, parity == 0))
        return false;
    return SUCCEEDED(queue->Wait(done_.Get(), nvof_.nextOutValue() - 1));
}

void FlowEstimator::recordMotion(ID3D12GraphicsCommandList* list, StateTracker& tracker, unsigned parity)
{
    for (ID3D12Resource* r : {raw_.Get(), reverse_.Get(), input_[0].Get(), input_[1].Get()})
        tracker.queueTransition(list, r, kRead);
    tracker.queueTransition(list, refined_.Get(), kWrite);
    tracker.flushBarriers(list);
    const float rc[8] = {bits(gridW_), bits(gridH_), bits(flowW_), bits(flowH_), bits(grid_), .004f, bits(1u), 0};
    refinePass_.bind(list, rc, gpuHandleOf(refinePass_, parity * 6).ptr, gpuHandleOf(refinePass_, parity * 6 + 5).ptr);
    dispatch(list, flowW_, flowH_);

    tracker.queueTransition(list, refined_.Get(), kRead);
    tracker.queueTransition(list, filled_.Get(), kWrite);
    tracker.flushBarriers(list);
    const float fc[8] = {bits(flowW_), bits(flowH_), .06f, .002f, 2.f, .5f, bits(0u), 0};
    fillPass_.bind(list, fc, gpuHandleOf(fillPass_, parity * 4).ptr, gpuHandleOf(fillPass_, parity * 4 + 3).ptr);
    dispatch(list, flowW_, flowH_);

    tracker.queueTransition(list, filled_.Get(), kRead);
    tracker.queueTransition(list, motion_.Get(), kWrite);
    tracker.flushBarriers(list);
    const float ac[8] = {bits(flowW_), bits(flowH_), bits(width_), bits(height_), 0, 0, 0, 0};
    adaptPass_.bind(list, ac, gpuHandleOf(adaptPass_, 0).ptr, gpuHandleOf(adaptPass_, 1).ptr);
    dispatch(list, width_, height_);

    // NVOF reads and writes its registered textures in COMMON.
    for (ID3D12Resource* r : {raw_.Get(), reverse_.Get(), input_[0].Get(), input_[1].Get()})
        tracker.queueTransition(list, r, kCommon);
    tracker.queueTransition(list, motion_.Get(), kRead);
    tracker.flushBarriers(list);
}

}  // namespace sfg::veyra_port
