#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Only attach the RAM image. Never share storage used by Android.
set -eu
image=/run/transfer.img
function_dir=/sys/kernel/config/usb_gadget/reno/functions/mass_storage.usb0
lun=$function_dir/lun.0
case "$1" in
    init)
        mformat -C -T 131072 -v RENO5PRO -i "$image" ::
        uname -a >/run/uname.txt
        mcopy -i "$image" /run/uname.txt ::UNAME.TXT
        mcopy -i "$image" ::UNAME.TXT /run/readback.txt
        [[ $(< /run/uname.txt) == "$(< /run/readback.txt)" ]]
        mkdir "$function_dir"
        echo 1 >"$lun/removable"
        if [[ $2 == timed ]]; then
            echo 1 >"$lun/ro"
        fi
        echo "$image" >"$lun/file"
        ln -s "$function_dir" /sys/kernel/config/usb_gadget/reno/configs/c.1/
        echo "CPH2201 USB RAM disk ready ($2)" >/dev/kmsg
        ;;
    list|get|put|attach)
        if [[ -n $(< "$lun/file") ]]; then
            echo 'Eject the USB disk on the host first.' >&2
            exit 1
        fi
        case "$1" in
            list) mdir -i "$image" :: ;;
            get) mcopy -i "$image" "::$2" /run/ ;;
            put) mcopy -i "$image" "$2" :: ;;
            attach) echo "$image" >"$lun/file" ;;
        esac
        ;;
    *) echo 'Use list, get NAME, put PATH or attach.' >&2; exit 2 ;;
esac
