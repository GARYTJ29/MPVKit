# Frame generation for Nuvio Desktop (Windows)

Nuvio's Windows player can generate extra video frames with one of two NVIDIA
runtimes: VFG (Video Frame Generation, made for video) or DLSS Frame Generation
(made for games). The pieces, all loaded at runtime:

| File | What it is | Where it comes from |
|---|---|---|
| `libmpv-2.dll` | mpv with the `vf_dlssfg` video filter | `build-libmpv.sh` (this folder) |
| `nuvio_fg.dll` | Bridge between mpv's D3D11 frames and DLSS-G (D3D12) or VFG (CUDA) | `bridge/` (CMake, MSVC) |
| `nvngx_dlssg.dll` | NVIDIA's DLSS-G runtime | NVIDIA DLSS SDK, `fetch-dlss-sdk.sh` |
| `nvidia-vfg\` | NVIDIA's VFG runtime: `cudart64_12.dll`, `NVCVImage.dll`, `nvngxruntime.dll`, `NVVideoEffects.dll`, `nvVFXVideoFrameGeneration.dll` | NVIDIA's `nvidia-vfx` 0.2.0.0 package on pypi.nvidia.com, `Get-NVIDIA-FrameGen.cmd` in NuvioDesktop |

The prebuilt `libmpv-2.dll` and `nuvio_fg.dll` are attached to this fork's
[releases](https://github.com/GARYTJ29/MPVKit/releases). The runtimes are
NVIDIA's files under NVIDIA's licenses, so the release doesn't carry them.
`fetch-dlss-sdk.sh` downloads it from github.com/NVIDIA/DLSS.

Requirements at runtime: an RTX 40 series GPU or newer and a current driver. DLSS
also needs hardware-accelerated GPU scheduling turned on in Windows, and an RTX 50
for 3x and 4x.
When something is missing, the filter logs `frame generation off: <reason>` and
passes video through unchanged. Nothing breaks, the player just plays normally.

## How it plugs into mpv

```
--hwdec=d3d11va --gpu-api=d3d11 --d3d11-adapter=NVIDIA
--vf=@nuviofg:dlssfg=multiplier=2:bridge=%<bytes>%C:\path\to\nuvio_fg.dll
```

- `multiplier` is 2 to 6. The GPU may cap it lower, and the filter logs the value
  it actually runs at: `DLSS frame generation 2x at 1920x1080`.
- `bridge` defaults to `stremio_fg.dll` on the DLL search path. Nuvio passes the
  full path, quoted with mpv's `%<byte length>%` syntax because of the `:` in it.
- `runtime-dir` defaults to the bridge's folder, which is where `nvngx_dlssg.dll` goes.
  The bridge also reads its options from it, after a `|`: `C:\dir|backend=vfg;quality=high`.
  They are listed in `bridge/stremio_fg.h`. The filter logs `DLSS frame generation`
  whichever runtime runs.
- It only accepts d3d11va frames (NV12 or P010). Put it first in the chain,
  before `d3d11vpp` (RTX Super Resolution / RTX HDR), which outputs RGB.

## VFG or DLSS

`fg_quality.exe` (built with the bridge) renders a synthetic camera pan with a
tracked subject, so the true in-between frames are known. 1080p, 2x, 40 pixels per
frame, on an RTX 5060 Laptop:

| | PSNR | Clearly wrong pixels | GPU time per real frame |
|---|---|---|---|
| DLSS | 21.6 dB | 6.8% | 2.8 ms |
| VFG Low | 32.7 dB | 1.0% | 1.6 ms |
| VFG Medium | 37.1 dB | 0.3% | 5.2 ms |
| VFG High | 38.2 dB | 0.2% | 27.6 ms |

- **DLSS ghosts in pans.** Feeding it real motion vectors (`flow=1`, NVIDIA's
  optical flow engine) doesn't help: DLSS-G 310.9 returns the same picture with
  exact, reversed or 20x vectors. The option stays off.
- **Scene cuts** (`cut=1`, the default): frames generated across a cut are replaced
  with the earlier real frame.
- **`antiflicker=1`** evens out brightness and sharpness between real and generated
  frames. It is meant for the eye and costs a little PSNR.
- **`edges=1`** repaired the borders in slow pans and made fast ones worse.

## Building libmpv

Run inside WSL (Ubuntu 24.04), as the user that owns the build tree:

```
wsl -d Ubuntu-24.04 -u root -- bash /mnt/c/<path>/MPVKit/Windows/FrameGen/build-libmpv.sh
```

It uses [shinchiro/mpv-winbuild-cmake](https://github.com/shinchiro/mpv-winbuild-cmake),
the same toolchain as the libmpv Nuvio shipped before. mpv is pinned to
`f6c116491` (v0.40.0-465), the version Nuvio already used, and gets two patches:

- `patches/mpv-vf_dlssfg.patch` adds the filter (`video/filter/vf_dlssfg.c`).
- `patches/mpv-angle-d3d9.patch` keeps mpv compiling against newer ANGLE headers.

The first run builds GCC and every dependency, which takes 1 to 3 hours. Later
runs only rebuild mpv, in a few minutes. Output lands in `out/x86_64/`.
The build tree (`~/mpv-winbuild`) can be shared with other projects that pin a
different mpv, since the script rewrites only `packages/mpv.cmake` each run.

## Building the bridge

```
bash Windows/FrameGen/fetch-dlss-sdk.sh
cmake -S Windows/FrameGen/bridge -B Windows/FrameGen/build -G "Visual Studio 17 2022" -A x64
cmake --build Windows/FrameGen/build --config Release
```

This gives `build/Release/nuvio_fg.dll`, plus `stremio_fg_smoke.exe`, a self-test
that moves a square across synthetic frames and checks where the runtime puts it
in the generated ones:

```
copy deps\dlss-sdk\lib\Windows_x86_64\rel\nvngx_dlssg.dll build\Release\
build\Release\stremio_fg_smoke.exe build\Release 2
```

The build compiles the shaders in `bridge/shaders` with `dxc.exe` from the Windows
SDK and links them into the DLL.

`SFG_OUTPUT_NAME` and `SFG_NGX_PROJECT_ID` (CMake cache variables) set the DLL
name and the GUID the app reports to NGX. The defaults are Nuvio's.

## Credits

The bridge and filter come from
[stremio-community-v5](https://github.com/GARYTJ29/stremio-community-v5).
The NGX setup, VFG backend, optical flow, anti-flicker and edge repair in
`bridge/veyra/` and `bridge/shaders/` are adapted from Veyra-NRVideo (GPL-3.0), see
`bridge/veyra/NOTICE.md`. The MIT-licensed headers in `bridge/third_party/` come from
[dxvk-nvapi](https://github.com/jp7677/dxvk-nvapi) (`nvofapi`, commit `1e0dc821`) and
[nv-codec-headers](https://github.com/FFmpeg/nv-codec-headers) (`ffnvcodec`). No
NVIDIA runtime or SDK library is stored in this repository.
