// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// NVIDIA Video Frame Generation (NVIDIA VFX SDK, "VideoFrameGeneration") on
// D3D12 frames through CUDA interop. Unlike DLSS-G it is made for video: it
// derives all motion from the two pictures.
//
// Adapted from Veyra-NRVideo's src/pipeline/VfgBackend.cpp, reduced to one
// model per session and submission from the calling thread. The Ampere
// compatibility patches are not included: RTX 40 and 50 only. See NOTICE.md.

#include <d3d12.h>
#include <wrl/client.h>

#include <memory>
#include <string>

namespace sfg::veyra_port {

class VfgBackend {
public:
    enum Quality { Low = 0, Medium = 1, High = 2 };  // the SDK's "Mode"

    VfgBackend();
    ~VfgBackend();
    VfgBackend(const VfgBackend&) = delete;
    VfgBackend& operator=(const VfgBackend&) = delete;

    static bool runtimePresent(const std::wstring& dir);

    // On failure, reason() says why in words fit for the user.
    bool initialize(ID3D12Device* device, const std::wstring& runtimeDir, uint32_t width, uint32_t height,
                    DXGI_FORMAT format, int multiplier, Quality quality);
    const std::string& reason() const;

    // Copies the real frame (in COPY_SOURCE) into the model's input `parity`.
    void recordCapture(ID3D12GraphicsCommandList* list, ID3D12Resource* frame, unsigned parity);
    // Queues the generated frames between the previous capture and `parity`,
    // after everything already on `queue`; `queue` then waits for them.
    bool generate(ID3D12CommandQueue* queue, unsigned parity);
    // Copies generated frame `sub` (1-based) into `frame` (in COPY_DEST).
    void recordOutput(ID3D12GraphicsCommandList* list, ID3D12Resource* frame, int sub);

    // False once CUDA reported a fault; queued D3D12 waits are released then.
    bool healthy();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sfg::veyra_port
