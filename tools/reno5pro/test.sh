#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Test only the known handset and only after verifying its current boot backup.
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$ROOT"
variant=${1:-test}
case "$variant" in
    test|shell|arch-test|arch-v2-test|arch-video-test|arch-radios-test|arch-shell) img="out/boot-$variant.img" ;;
    *) echo 'Specify test, shell, arch-test, arch-v2-test, arch-video-test, arch-radios-test or arch-shell' >&2; exit 2 ;;
esac
serial=$(adb get-serialno)
[[ $serial == $(cat .work/device/serial) ]]
[[ $(adb -s "$serial" shell getprop ro.product.model) == CPH2201 ]]
sha256sum -c .work/device/original-boot.sha256
sha256sum -c "$img.sha256"
hash=$(adb -s "$serial" shell su -c 'sha256sum /dev/block/by-name/boot' | cut -d' ' -f1)
[[ $hash == $(cut -d' ' -f1 .work/device/original-boot.sha256) ]]
adb -s "$serial" reboot bootloader
fb() { timeout 30 fastboot -s "$serial" "$@"; }
fb getvar product 2>&1 | grep -F 'product: k6889v1_64_k419'
fb getvar unlocked 2>&1 | grep -F 'unlocked: yes'
fb getvar partition-size:boot 2>&1 | grep -F 'partition-size:boot: 2000000'
fb flash boot "$img"
fb reboot
