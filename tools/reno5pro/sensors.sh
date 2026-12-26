#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Take adjacent axes from one NanoHub sample. Never use the PMIC ADC as a fallback.
set -u
for hub in /sys/bus/iio/devices/iio:device*; do
    [[ -r $hub/name && $(<"$hub/name") == mt6885-nanohub ]] && break
done
if [[ ! -r $hub/name || $(<"$hub/name") != mt6885-nanohub ]]; then
    echo 'CPH2201 NanoHub unavailable'
    exit 1
fi
cd "$hub" || exit 1
status=0
for sensor in accel anglvel magn illuminance; do
    if [[ $sensor == illuminance ]]; then
        attrs=(in_illuminance_raw)
        sensor=illuminance_raw
    else
        attrs=(in_"$sensor"_{x,y,z}_raw)
    fi
    values=()
    for attr in "${attrs[@]}"; do
        if ! read -r value <"$attr" || [[ ! $value =~ ^-?[0-9]+$ ]]; then
            echo "CPH2201 NanoHub read failed at $attr"
            status=1
            continue 2
        fi
        values+=("$value")
    done
    echo "CPH2201 NanoHub $sensor ${values[*]}"
done
exit "$status"
