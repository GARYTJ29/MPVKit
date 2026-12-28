// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Keeps generated frames from blending two shots: when a pair of real frames
// crosses a hard cut, every frame generated between them is replaced with the
// earlier one, so the cut lands exactly on the real frame. Decided and applied
// on the GPU (predication), without a readback, as Veyra does for its VFG
// backend; the test itself (SceneCut.hlsl) is different.

#include "GpuPassUtils.h"

namespace sfg::veyra_port {

class SceneCut {
public:
    bool initialize(ID3D12Device* device, bool hdr, ID3D12Resource* const (&real)[2],
                    ::veyra::pipeline::DescriptorStager& stager);
    // Compares real[parity] with the frame before it.
    void record(ID3D12GraphicsCommandList* list, ::veyra::pipeline::StateTracker& tracker, unsigned parity);
    // Replaces `generated` with the earlier real frame if record() found a cut.
    void compose(ID3D12GraphicsCommandList* list, ::veyra::pipeline::StateTracker& tracker, ID3D12Resource* generated,
                 unsigned parity);

private:
    float noise_ = 1.0f;
    ID3D12Resource* real_[2]{};
    Microsoft::WRL::ComPtr<ID3D12Resource> flag_;
    ::veyra::pipeline::ComputePass pass_;
};

}  // namespace sfg::veyra_port
