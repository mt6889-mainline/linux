# SPDX-License-Identifier: GPL-2.0-only
ROOT=$(cd -P "$(dirname "${BASH_SOURCE[0]}")" && cd ../../.. && pwd -P)
export ROOT TMPDIR="$ROOT/.work/tmp" XDG_CACHE_HOME="$ROOT/.work/cache"
export TMP="$TMPDIR" TEMP="$TMPDIR" PYTHONDONTWRITEBYTECODE=1
mkdir -p "$TMPDIR" "$XDG_CACHE_HOME" "$ROOT/out"
export LOCALVERSION=""
export ARCH=arm64 LLVM="$ROOT/clang/bin/" CROSS_COMPILE=aarch64-linux-gnu-
export KBUILD_BUILD_USER=reno KBUILD_BUILD_HOST=mainline
kernel_make() { make -C "$ROOT/linux-7.4" O="$ROOT/.work/kernel" -j"${JOBS:-8}" "$@"; }
