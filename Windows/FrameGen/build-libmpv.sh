#!/usr/bin/env bash
# Builds Nuvio Desktop's Windows libmpv-2.dll with the vf_dlssfg filter
# (DLSS Frame Generation), inside WSL (Ubuntu 24.04).
#
# Uses shinchiro/mpv-winbuild-cmake, the toolchain behind the libmpv builds
# Nuvio already ships. mpv is pinned to the commit of the DLL Nuvio shipped
# before frame generation (v0.40.0-465-gf6c116491) and patched with
# patches/mpv-angle-d3d9.patch and patches/mpv-vf_dlssfg.patch.
#
# The first run builds GCC and every dependency (1-3 h). Later runs only
# rebuild mpv. Output: out/x86_64/{libmpv-2.dll,libmpv.dll.a} next to this script.
#
#   wsl -d Ubuntu-24.04 -u root -- bash /mnt/c/<path>/Windows/FrameGen/build-libmpv.sh
#
# The build itself happens in $MPV_WINBUILD_DIR (default ~/mpv-winbuild) on
# the Linux filesystem, which is many times faster than /mnt/c. The same tree
# can be shared with other projects that pin a different mpv: only
# packages/mpv.cmake is rewritten, from the toolchain's own copy, on every run.
#
# BUILD_CPUS (default 6) pins the build to that many cores. Package builds size
# their job counts from nproc; on a WSL VM capped at 8 GB more jobs than this
# get the compiler OOM-killed on the bigger dependencies.
set -euo pipefail

BUILD_CPUS="${BUILD_CPUS:-6}"
if [ -z "${NFG_PINNED:-}" ] && [ "$(nproc)" -gt "$BUILD_CPUS" ]; then
    export NFG_PINNED=1
    exec taskset -c "0-$((BUILD_CPUS - 1))" bash "$0" "$@"
fi

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${MPV_WINBUILD_DIR:-$HOME/mpv-winbuild}"
TOOLCHAIN_REV="${TOOLCHAIN_REV:-7e36e1eab5}"
MPV_REV="${MPV_REV:-f6c116491a82314332f8ded74fc92b2b5cdf7e25}"
PATCHES=("$HERE/patches/mpv-angle-d3d9.patch" "$HERE/patches/mpv-vf_dlssfg.patch")
OUT="$HERE/out/x86_64"

mkdir -p "$WORK"
if [ ! -d "$WORK/src/.git" ]; then
    git clone -q https://github.com/shinchiro/mpv-winbuild-cmake.git "$WORK/src"
fi
if [ "$(git -C "$WORK/src" rev-parse --short=10 HEAD)" != "$TOOLCHAIN_REV" ]; then
    git -C "$WORK/src" fetch -q origin
    git -C "$WORK/src" checkout -q -f "$TOOLCHAIN_REV"
fi

# A reference clone of mpv at the pinned commit, to read its meson options.
REF="$WORK/mpv-ref"
if [ ! -d "$REF/.git" ]; then
    git clone -q --filter=tree:0 https://github.com/mpv-player/mpv.git "$REF"
fi
git -C "$REF" cat-file -e "$MPV_REV^{commit}" 2>/dev/null || git -C "$REF" fetch -q origin
git -C "$REF" show "$MPV_REV:meson.options" > "$WORK/mpv-ref.options"

# Start from the toolchain's own mpv.cmake, then pin mpv, add the patches, and
# drop the options this mpv doesn't know, along with the dependencies only those
# options needed. VapourSynth is turned off: Nuvio never loads .vpy scripts.
git -C "$WORK/src" show "HEAD:packages/mpv.cmake" > "$WORK/mpv.cmake.new"
python3 - "$WORK/mpv.cmake.new" "$MPV_REV" "$WORK/mpv-ref.options" "${PATCHES[@]}" <<'EOF'
import re, sys
path, rev, options, *patches = sys.argv[1:]
known = set(re.findall(r"^option\('([a-z0-9_-]+)'", open(options).read(), re.M))
builtin = {'debug', 'optimization', 'b_ndebug', 'b_lto', 'buildtype', 'default_library'}
deps_for = {'libcurl': 'curl', 'subrandr': 'subrandr', 'vapoursynth': 'vapoursynth'}
s = open(path).read()
apply = ' COMMAND '.join(f'git apply --whitespace=nowarn {p}' for p in patches)
s = s.replace('    GIT_CLONE_FLAGS "--filter=tree:0"\n',
              f'    GIT_CLONE_FLAGS "--filter=tree:0"\n    GIT_TAG {rev}\n'
              f'    PATCH_COMMAND {apply}\n', 1)
s = s.replace('-Dvapoursynth=enabled', '-Dvapoursynth=disabled')
dropped = []
for opt in sorted(set(re.findall(r'-D([a-z0-9_-]+)=', s))):
    if opt in known or opt in builtin:
        continue
    s = re.sub(rf'\n[ \t]*-D{re.escape(opt)}=[^\n]*', '', s)
    dropped.append(opt)
for opt, dep in deps_for.items():
    if opt in dropped or opt == 'vapoursynth':
        s = s.replace(f'        {dep}\n', '')
open(path, 'w').write(s)
print('mpv.cmake: dropped options:', ', '.join(dropped) or 'none')
EOF
grep -q "GIT_TAG $MPV_REV" "$WORK/mpv.cmake.new"
# Only replace the file when it changed, so CMake doesn't redo every package.
if ! cmp -s "$WORK/mpv.cmake.new" "$WORK/src/packages/mpv.cmake"; then
    cp "$WORK/mpv.cmake.new" "$WORK/src/packages/mpv.cmake"
fi

if [ ! -f "$WORK/build64/build.ninja" ]; then
    cmake -DTARGET_ARCH=x86_64-w64-mingw32 -DGCC_ARCH=x86-64 \
          -DSINGLE_SOURCE_LOCATION="$WORK/packages" -DRUSTUP_LOCATION="$WORK/rustup" \
          -G Ninja -B "$WORK/build64" -S "$WORK/src"
fi
cd "$WORK/build64"
ninja gcc
# Fresh mpv clone + patch on every run: drop its source and its ExternalProject
# state together (removing only the source leaves the "already cloned" stamp).
rm -rf "$WORK/packages/mpv" "$WORK/build64/packages/mpv-prefix"
ninja mpv
# The toolchain packages the DLL into build64/mpv-dev-x86_64-<date>-git-<rev>/
# and deletes the build directory.
BUILT="$(ls -td "$WORK"/build64/mpv-dev-x86_64-*-git-"${MPV_REV:0:10}" 2>/dev/null | head -1)"
if [ -z "$BUILT" ] || [ ! -f "$BUILT/libmpv-2.dll" ] || [ "$BUILT/libmpv-2.dll" -ot "$WORK/packages/mpv/video/filter/vf_dlssfg.c" ]; then
    echo "mpv build failed; see $WORK/build64/packages/mpv-prefix/src/mpv-stamp/" >&2
    exit 1
fi
mkdir -p "$OUT/include/mpv"
cp "$BUILT/libmpv-2.dll" "$BUILT/libmpv.dll.a" "$OUT/"
cp "$BUILT/include/mpv/"*.h "$OUT/include/mpv/"
echo "libmpv with vf_dlssfg: $OUT/libmpv-2.dll"
