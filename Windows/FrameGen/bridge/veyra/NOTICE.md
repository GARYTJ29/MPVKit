# Code adapted from Veyra-NRVideo

The files in this folder and most shaders in `../shaders` are derived from **Veyra-NRVideo**
(<https://github.com/Likely7/Veyra-NRVideo>), licensed under the GNU General
Public License v3.0. They remain under GPL-3.0, like this repository.

Source commits: `c4c4be1f` (Veyra 2.2.1) for `dlssg.*`, `293e2c22` (Veyra 2.2.7) for the rest.

| File here | Derived from |
|---|---|
| `dlssg.h`, `dlssg.cpp` | `src/ngx/NgxCoreHost.cpp`, `src/ngx/DlssFgBackend.cpp`, `include/veyra/ngx/NgxCoreHost.h`, `include/veyra/ngx/DlssFgBackend.h` |
| `vfg.h`, `vfg.cpp` | `src/pipeline/VfgBackend.cpp` |
| `flow.h`, `flow.cpp` | the optical flow steps of `src/pipeline/EnhanceGraph.cpp` |
| `NvOfSession.h`, `NvOfSession.cpp` | the files of the same name |
| `BorderGuard.h`, `BorderGuard.cpp`, `../shaders/BorderGuard*.hlsl` | the files of the same name |
| `FgAntiFlicker.h`, `FgAntiFlicker.cpp`, `../shaders/FgAntiFlicker*.hlsl` | the files of the same name |
| `GpuPassUtils.h`, `../shaders/Flow{Refine,Fill,Adapt}.hlsl`, `../shaders/HdrColor.hlsli` | the files of the same name |
| `scenecut.h`, `scenecut.cpp` | the idea of its predicated cut handling; the detector (`../shaders/SceneCut.hlsl`) is new |

Also adapted, in `../stremio_fg.cpp`: the constant depth / zero motion inputs
and the DLSS-G call sequence used by Veyra's `src/pipeline/EnhanceGraph.cpp`.

## Changes (2026-11-27)

- Merged the NGX core host and the DLSS-G backend into one unit, in a new
  namespace (`sfg::veyra`).
- Removed the ANR provider, the FG compatibility session, DLSS-G performance
  ("lite") mode, and all architecture-unlock / NVAPI spoofing paths.
  Frame generation only runs where NVIDIA's runtime supports it natively.
- Replaced Veyra's logger and `Status` type with a logging callback and
  `bool` results.
- Updated for DLSS SDK 310.9.16 (`nvsdk_ngx_helpers_dlssg_d3d.h`).

## Changes (2026-12-29)

- Compiled the shaders into the DLL instead of loading them from a folder.
- Cut the 2.2.7 passes down to what this bridge uses: BorderGuard only with its own
  flow, no diagnostics UI, no RTX 30 patches or other architecture unlocks for VFG.
- Logging goes to the bridge's callback.
- Replaced the cut detector: Veyra's thresholds found 7 of about 100 cuts in film.

## Not included

No NVIDIA SDK headers, libraries or runtimes are stored in this repository.
The build fetches the public DLSS SDK headers and static library
(`deps/dlss-sdk`, git-ignored), and users supply `nvngx_dlssg.dll` and the VFG runtime themselves.

This project is not affiliated with or endorsed by Veyra.
