#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
if [[ ${1:-} == arch-v2-test ]]; then
    export RENO_DISPLAY=v2
else
    export RENO_DISPLAY=lk
fi
source "$(dirname "$0")/env.sh"
cd "$ROOT"
case "${1:-}" in
    test|arch-test|arch-v2-test) seconds=45 ;;
    shell|arch-shell) seconds=0 ;;
    *) echo 'Specify test, shell, arch-test, arch-v2-test or arch-shell' >&2; exit 2 ;;
esac
kernel_make reno5pro_defconfig
if [[ $RENO_DISPLAY == v2 ]]; then
    kernel_make reno5pro-v2.config
    for opt in DRM_MEDIATEK_V2 DRM_PANEL_OPPO_ANA6705 MTK_CMDQ_MBOX_EXT MTK_MML DRM_PANFROST; do
        grep -qx "CONFIG_$opt=y" "$RENO_BUILD/.config"
    done
fi
kernel_make Image headers "mediatek/$RENO_DTB.dtb"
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
