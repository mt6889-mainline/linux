# SPDX-License-Identifier: GPL-2.0-only
ROOT=$(cd -P "$(dirname "${BASH_SOURCE[0]}")" && cd ../../.. && pwd -P)
export ROOT TMPDIR="$ROOT/.work/tmp" XDG_CACHE_HOME="$ROOT/.work/cache"
export TMP="$TMPDIR" TEMP="$TMPDIR" PYTHONDONTWRITEBYTECODE=1
mkdir -p "$TMPDIR" "$XDG_CACHE_HOME" "$ROOT/out"
export LOCALVERSION=""
export ARCH=arm64 LLVM="$ROOT/clang/bin/" CROSS_COMPILE=aarch64-linux-gnu-
export KBUILD_BUILD_USER=reno KBUILD_BUILD_HOST=mainline
if [[ ${RENO_DISPLAY:-lk} == v2 ]]; then
    export RENO_BUILD="$ROOT/.work/vendor" RENO_DTB=mt6885-oppo-reno5pro-v2
elif [[ ${RENO_DISPLAY:-lk} == video ]]; then
    export RENO_BUILD="$ROOT/.work/video" RENO_DTB=mt6885-oppo-reno5pro-video
elif [[ ${RENO_DISPLAY:-lk} == radios ]]; then
    export RENO_BUILD="$ROOT/.work/radio" RENO_DTB=mt6885-oppo-reno5pro-radios
else
    export RENO_BUILD="$ROOT/.work/kernel" RENO_DTB=mt6885-oppo-reno5pro
fi
kernel_make() { make -C "$ROOT/linux-7.4" O="$RENO_BUILD" -j"${JOBS:-8}" "$@"; }
