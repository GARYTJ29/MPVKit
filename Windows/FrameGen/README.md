# DLSS frame generation for Nuvio Desktop (Windows)

Nuvio's Windows player can run NVIDIA DLSS Frame Generation on video. It takes
three pieces, all loaded at runtime from the folder that holds `player_bridge.dll`:

| File | What it is | Where it comes from |
|---|---|---|
| `libmpv-2.dll` | mpv with the `vf_dlssfg` video filter | `build-libmpv.sh` (this folder) |
| `nuvio_fg.dll` | Bridge between mpv's D3D11 frames and DLSS-G (D3D12) | `bridge/` (CMake, MSVC) |
| `nvngx_dlssg.dll` | NVIDIA's DLSS-G runtime | NVIDIA DLSS SDK, `fetch-dlss-sdk.sh` |

The prebuilt `libmpv-2.dll` and `nuvio_fg.dll` are attached to this fork's
[releases](https://github.com/GARYTJ29/MPVKit/releases). `nvngx_dlssg.dll` is
NVIDIA's file under NVIDIA's license, so the release doesn't carry it.
`fetch-dlss-sdk.sh` downloads it from github.com/NVIDIA/DLSS.

Requirements at runtime: an RTX 40 series GPU or newer (RTX 50 for 3x and 4x),
a current driver, and hardware-accelerated GPU scheduling turned on in Windows.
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
- It only accepts d3d11va frames (NV12 or P010). Put it first in the chain,
  before `d3d11vpp` (RTX Super Resolution / RTX HDR), which outputs RGB.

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
that moves a square across synthetic frames and checks where DLSS-G puts it
in the generated ones:

```
copy deps\dlss-sdk\lib\Windows_x86_64\rel\nvngx_dlssg.dll build\Release\
build\Release\stremio_fg_smoke.exe build\Release 2
```

`SFG_OUTPUT_NAME` and `SFG_NGX_PROJECT_ID` (CMake cache variables) set the DLL
name and the GUID the app reports to NGX. The defaults are Nuvio's.

## Credits

The bridge and filter come from
[stremio-community-v5](https://github.com/GARYTJ29/stremio-community-v5).
The NGX setup in `bridge/veyra/` is adapted from Veyra-NRVideo (GPL-3.0), see
`bridge/veyra/NOTICE.md`. No NVIDIA SDK files are stored in this repository.
