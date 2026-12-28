// SPDX-License-Identifier: GPL-3.0-only
#include "scenecut.h"

namespace sfg::veyra_port {

using namespace ::veyra::pipeline;

bool SceneCut::initialize(ID3D12Device* device, bool hdr, ID3D12Resource* const (&real)[2],
                          DescriptorStager& stager)
{
    noise_ = hdr ? 0.5f : 1.0f;  // PQ packs film into about half the code range
    real_[0] = real[0];
    real_[1] = real[1];
    D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = 256;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    std::vector<uint8_t> cs;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                               IID_PPV_ARGS(&flag_))) ||
        !pass_.loadShader("SceneCut.dxil", cs) || !pass_.create(device, cs, 6, 2, 1, 8, 0, true))
        return false;
    D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
    ud.Format = DXGI_FORMAT_R32_TYPELESS;
    ud.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    ud.Buffer.NumElements = UINT(bd.Width / 4);
    ud.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    for (unsigned p = 0; p < 2; ++p) {
        stager.stageSrv(real[1 - p], nullptr, pass_.heap.Get(), p * 3);
        stager.stageSrv(real[p], nullptr, pass_.heap.Get(), p * 3 + 1);
        device->CreateUnorderedAccessView(flag_.Get(), nullptr, &ud, cpuHandleOf(pass_, p * 3 + 2));
    }
    return true;
}

void SceneCut::record(ID3D12GraphicsCommandList* list, StateTracker& tracker, unsigned parity)
{
    for (auto* r : real_)
        tracker.queueTransition(list, r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    tracker.queueTransition(list, flag_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    tracker.flushBarriers(list);
    const float c[8] = {noise_};
    pass_.bind(list, c, gpuHandleOf(pass_, parity * 3).ptr, gpuHandleOf(pass_, parity * 3 + 2).ptr);
    list->Dispatch(1, 1, 1);
    tracker.transition(list, flag_.Get(), D3D12_RESOURCE_STATE_PREDICATION);
}

void SceneCut::compose(ID3D12GraphicsCommandList* list, StateTracker& tracker, ID3D12Resource* generated, unsigned parity)
{
    tracker.queueTransition(list, real_[1 - parity], D3D12_RESOURCE_STATE_COPY_SOURCE);
    tracker.queueTransition(list, generated, D3D12_RESOURCE_STATE_COPY_DEST);
    tracker.flushBarriers(list);
    // EQUAL_ZERO skips the copy while the flag is 0, i.e. when there was no cut.
    list->SetPredication(flag_.Get(), 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    list->CopyResource(generated, real_[1 - parity]);
    list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
}

}  // namespace sfg::veyra_port
