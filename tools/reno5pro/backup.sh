#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Run once from rooted Android. Leave a previous snapshot untouched.
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$ROOT"
umask 077
serial=$(adb get-serialno)
[[ -n $serial && $(adb -s "$serial" shell getprop ro.product.model) == CPH2201 ]]
if [[ -e .work/device ]]; then
    echo 'Existing .work/device directory. No files changed.' >&2
    exit 1
fi
snapshot=$(mktemp -d "$ROOT/.work/backup.XXXXXXXX")
trap 'rm -rf -- "$snapshot"' EXIT
printf '%s\n' "$serial" >"$snapshot/serial"
adb -s "$serial" exec-out su -c 'cat /dev/block/by-name/boot' >"$snapshot/original-boot.img"
[[ $(stat -c %s "$snapshot/original-boot.img") == 33554432 ]]
hash=$(adb -s "$serial" shell su -c 'sha256sum /dev/block/by-name/boot' | cut -d' ' -f1)
[[ $hash == $(sha256sum "$snapshot/original-boot.img" | cut -d' ' -f1) ]]
printf '%s  .work/device/original-boot.img\n' "$hash" >"$snapshot/original-boot.sha256"
adb -s "$serial" exec-out su -c 'cat /sys/firmware/fdt' >"$snapshot/live.dtb"
python3 - "$snapshot/live.dtb" <<'PY'
from pathlib import Path
import struct
import sys

blob = Path(sys.argv[1]).read_bytes()
magic, size = struct.unpack_from('>II', blob)
if magic != 0xd00dfeed or size > len(blob) or b'mediatek,MT6885\0' not in blob:
    sys.exit('Missing or incomplete LK device tree')
PY
mv -Tn "$snapshot" .work/device
[[ ! -e $snapshot ]]
sha256sum -c .work/device/original-boot.sha256
