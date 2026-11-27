#!/usr/bin/env bash
# Fetches the parts of NVIDIA's public DLSS SDK (github.com/NVIDIA/DLSS) that
# frame generation needs into Windows/FrameGen/deps/dlss-sdk:
#
#   include/, lib/.../x64/nvsdk_ngx_s*.lib  to build the bridge
#   lib/.../rel/nvngx_dlssg.dll              NVIDIA's DLSS-G runtime, shipped next to the bridge
#
# Nothing here is committed: the SDK is under NVIDIA's license (LICENSE.txt).
set -euo pipefail
TAG="${DLSS_SDK_TAG:-v310.9.16}"
HERE="$(cd "$(dirname "$0")" && pwd)"
DEST="$HERE/deps/dlss-sdk"

if [ ! -d "$DEST/.git" ]; then
    mkdir -p "$DEST"
    git -C "$DEST" init -q
    git -C "$DEST" remote add origin https://github.com/NVIDIA/DLSS.git
    git -C "$DEST" config core.sparseCheckout true
    cat > "$DEST/.git/info/sparse-checkout" <<'LIST'
include/
lib/Windows_x86_64/x64/nvsdk_ngx_s.lib
lib/Windows_x86_64/x64/nvsdk_ngx_s_dbg.lib
lib/Windows_x86_64/rel/nvngx_dlssg.dll
LICENSE.txt
LIST
fi
git -C "$DEST" fetch -q --depth 1 --filter=blob:none origin tag "$TAG"
git -C "$DEST" checkout -q "$TAG"
echo "DLSS SDK $TAG ready in $DEST"
