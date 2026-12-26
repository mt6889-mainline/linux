#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$ROOT"
r=$(mktemp -d "$ROOT/.work/ramdisk.XXXXXXXX")
trap 'rm -rf -- "$r"' EXIT
chmod 0755 "$r"
mkdir -p "$r"/{proc,dev,sys,run,etc/terminfo/v}
if [[ $3 == arch-* ]]; then
    arch_args=()
    if [[ $3 == arch-radios-test ]]; then
        arch_args+=(--radios)
    fi
    LC_ALL=C python3 linux-7.4/tools/reno5pro/arch-root.py "$r" "${arch_args[@]}"
    wave=.work/device/aw8697_haptic_235.bin
    if [[ -f $wave ]] && grep -qx CONFIG_INPUT_AW8697=y "$RENO_BUILD/.config"; then
        hash=293b0d5283f7e11364dfe44e43dd3ad99fc187d1ee1ee92a318b6ac4b6864d73
        echo "$hash  $wave" | sha256sum -c -
        install -Dm644 "$wave" "$r/usr/lib/firmware/aw8697_haptic_235.bin"
    fi
    if grep -qx CONFIG_MTK_MT6885_NANOHUB=y "$RENO_BUILD/.config"; then
        cal=.work/device/sensor-cal
        if [[ -f $cal ]]; then
            [[ $(stat -c %s "$cal") == 28 ]]
            cmp -s "$cal.serial" .work/device/serial
            install -Dm600 "$cal" "$r/usr/lib/firmware/mediatek/cph2201-nanohub-cal.bin"
        fi
        install -m755 linux-7.4/tools/reno5pro/sensors.sh "$r/usr/bin/sensors"
    fi
    install -m755 linux-7.4/tools/reno5pro/transfer.sh "$r/usr/bin/transfer"
else
    LC_ALL=C python3 linux-7.4/tools/reno5pro/phone-tools.py
    cp -a .work/phone-tools/{system,bin} "$r/"
    cp /usr/share/terminfo/v/vt100 "$r/etc/terminfo/v/"
    mkdir -p "$r/linkerconfig"
    cat >"$r/linkerconfig/ld.config.txt" <<'END'
dir.ram = /bin
[ram]
namespace.default.isolated = false
namespace.default.search.paths = /system/lib64
END
fi
if [[ ${TEST_DEEP:-0} == 1 && ( $1 == 0 || ${TEST_S2IDLE:-0} != 0 || $3 != arch-*-test ) ]]; then
    echo 'Use TEST_DEEP=1 alone on a timed v2 build' >&2
    exit 2
fi
compile=(clang/bin/clang --target=aarch64-linux-gnu -fuse-ld=lld -Os -static -nostdlib -nostdinc
    -fno-stack-protector -fno-asynchronous-unwind-tables -ffreestanding -Wall
    -isystem linux-7.4/tools/include/nolibc -isystem "$RENO_BUILD/usr/include")
if [[ $3 == arch-video-test ]]; then
    python3 linux-7.4/tools/reno5pro/vcu-tools.py install "$r"
    for tool in test-jpeg test-vcu-dma; do
        "${compile[@]}" -o "$r/usr/bin/$tool" "linux-7.4/tools/reno5pro/$tool.c"
    done
fi
if [[ $3 == arch-radios-test ]]; then
    python3 linux-7.4/tools/reno5pro/radio-firmware.py install "$r"
    for tool in test-bt test-wifi; do
        "${compile[@]}" -o "$r/usr/bin/$tool" "linux-7.4/tools/reno5pro/$tool.c"
    done
fi
"${compile[@]}" \
    -DVENDOR_DISPLAY=$([[ $3 == arch-v2-test || $3 == arch-video-test || $3 == arch-radios-test ]] && echo 1 || echo 0) \
    -DTEST_AUDIO="${TEST_AUDIO:-0}" -DTIMEOUT="$1" -DTEST_S2IDLE="${TEST_S2IDLE:-0}" \
    -DTEST_DEEP="${TEST_DEEP:-0}" -o "$r/init" linux-7.4/tools/reno5pro/init.c
(
    cd "$r"
    find . -print0 | sort -z | cpio --quiet --null -o --format=newc --owner=0:0 | gzip -n -9
) >"$2"
