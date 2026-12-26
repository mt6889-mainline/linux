#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
umask 077
if [[ ${1:-} == arch-radios-test ]]; then
    export RENO_DISPLAY=radios
elif [[ ${1:-} == arch-video-test ]]; then
    export RENO_DISPLAY=video
elif [[ ${1:-} == arch-v2-test ]]; then
    export RENO_DISPLAY=v2
else
    export RENO_DISPLAY=lk
fi
source "$(dirname "$0")/env.sh"
cd "$ROOT"
case "${1:-}" in
    test|arch-test|arch-v2-test|arch-video-test|arch-radios-test) seconds=45 ;;
    shell|arch-shell) seconds=0 ;;
    *) echo 'Specify test, shell, arch-test, arch-v2-test, arch-video-test, arch-radios-test or arch-shell' >&2; exit 2 ;;
esac
kernel_make reno5pro_defconfig
if [[ $RENO_DISPLAY != lk ]]; then
    kernel_make reno5pro-v2.config
    for opt in DRM_MEDIATEK_V2 DRM_PANEL_OPPO_ANA6705 MTK_CMDQ_MBOX_EXT MTK_MML DRM_PANFROST; do
        grep -qx "CONFIG_$opt=y" "$RENO_BUILD/.config"
    done
fi
if [[ $RENO_DISPLAY == video ]]; then
    kernel_make reno5pro-video.config
    for opt in COMPAT COMPAT_32BIT_TIME VIDEO_MEDIATEK_JPEG VIDEO_MEDIATEK_VCU \
               VIDEO_MEDIATEK_VCU_DMA VIDEO_MEDIATEK_VCU_TEST MTK_IOMMU; do
        grep -qx "CONFIG_$opt=y" "$RENO_BUILD/.config"
    done
fi
if [[ $RENO_DISPLAY == radios ]]; then
    kernel_make reno5pro-radios.config
    for opt in MTK_COMBO MTK_COMBO_WIFI MTK_COMBO_BT MTK_BTIF BT CFG80211 DMA_DECLARE_COHERENT; do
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
