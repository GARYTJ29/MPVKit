// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Motion vectors for DLSS-G from NVIDIA's hardware optical flow.
//
// Adapted from the optical-flow steps of Veyra-NRVideo's EnhanceGraph.cpp:
// NVOF in both directions, then FlowRefine (per-pixel choice between
// neighbouring cells) and FlowFill (disoccluded pixels), then scaled to the
// video size. See NOTICE.md.

#include "GpuPassUtils.h"
#include "NvOfSession.h"

namespace sfg::veyra_port {

class FlowEstimator {
public:
    ~FlowEstimator();

    // real: the two alternating frame textures, indexed by parity.
    bool initialize(ID3D12Device* device, ID3D12Fence* frameFence, uint32_t width, uint32_t height,
                    ID3D12Resource* const (&real)[2], ::veyra::pipeline::DescriptorStager& stager);

    // 1. Copies real[parity] into the flow input. The caller submits the list
    //    and signals frameFence.
    void recordInput(ID3D12GraphicsCommandList* list, ::veyra::pipeline::StateTracker& tracker, unsigned parity);
    // 2. Runs the flow engine once frameFence reaches `ready`; `queue` waits for the result.
    bool execute(ID3D12CommandQueue* queue, uint64_t ready, unsigned parity);
    // 3. Refines the vectors into motion(), left readable by compute shaders.
    void recordMotion(ID3D12GraphicsCommandList* list, ::veyra::pipeline::StateTracker& tracker, unsigned parity);

    // R16G16_FLOAT at the video size: current -> previous, in pixels.
    ID3D12Resource* motion() const { return motion_.Get(); }

private:
    template <typename T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;

    uint32_t width_ = 0, height_ = 0;    // video
    uint32_t flowW_ = 0, flowH_ = 0;     // flow input
    uint32_t gridW_ = 0, gridH_ = 0, grid_ = 4;
    ID3D12Resource* real_[2]{};
    ComPtr<ID3D12Resource> input_[2], raw_, cost_, reverse_, reverseCost_, refined_, filled_, motion_;
    ComPtr<ID3D12Fence> done_;
    ::veyra::ngx::NvOfSession nvof_;
    ::veyra::pipeline::ComputePass inputPass_, refinePass_, fillPass_, adaptPass_;
};

}  // namespace sfg::veyra_port
