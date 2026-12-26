#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$ROOT"
case "${1:-}" in
    test|arch-test) seconds=45 ;;
    shell|arch-shell) seconds=0 ;;
    *) echo 'Specify test, shell, arch-test or arch-shell' >&2; exit 2 ;;
esac
kernel_make reno5pro_defconfig
kernel_make Image headers mediatek/mt6885-oppo-reno5pro.dtb
bash linux-7.4/tools/reno5pro/check-handoff.sh
ramdisk="out/initramfs-$1.cpio.gz"
bash linux-7.4/tools/reno5pro/ramdisk.sh "$seconds" "$ramdisk" "$1"
img="out/boot-$1.img"
python3 -E linux-7.4/tools/reno5pro/pack.py "$img" "$ramdisk"
key=.work/reno5pro-development.pem
if [[ ! -f $key ]]; then
    (umask 077; openssl genrsa -out "$key" 2048)
fi
avbtool add_hash_footer --image "$img" --partition_name boot --partition_size 33554432 \
    --algorithm SHA256_RSA2048 --key "$key" --hash_algorithm sha256
mkdir -p .work/verify
ln -sfn "$ROOT/$img" .work/verify/boot.img
avbtool verify_image --image .work/verify/boot.img --key "$key"
sha256sum "$img" >"$img.sha256"
