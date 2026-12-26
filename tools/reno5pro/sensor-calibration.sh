#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Read only the CPH2201 v2 static offsets. Never copy the full custom partition.
set -euo pipefail
umask 077
source "$(dirname "$0")/env.sh"
cd "$ROOT"
serial=$(cat .work/device/serial)
[[ $(adb -s "$serial" shell getprop ro.product.model) == CPH2201 ]]
file=.work/device/sensor-cal
if [[ -e $file || -e $file.serial ]]; then
    echo 'Move existing sensor calibration and its serial file aside first.' >&2
    exit 1
fi
work=$(mktemp -d "$ROOT/.work/device/calibration.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
# sensor_config_info_t starts its Sensor field at byte 80. The v2 gain,
# accelerometer and gyro fields begin at offsets 40, 80 and 120 inside it.
read_words() {
    local command="dd if=/dev/block/by-name/oplus_custom bs=4 skip=$1 count=$2 2>/dev/null"
    adb -s "$serial" exec-out su -c "$command" >"$work/words"
    [[ $(stat -c %s "$work/words") == $((4 * $2)) ]]
    cmp "$work/words" <(adb -s "$serial" exec-out su -c "$command")
    cat "$work/words" >>"$work/record"
}
read_words 30 1
read_words 40 3
read_words 50 3
cp .work/device/serial "$file.serial"
mv "$work/record" "$file"
echo 'Saved and verified 28 bytes of CPH2201 factory calibration.'
