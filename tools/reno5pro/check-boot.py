#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check one extracted CPH2201 console. Never open the phone or a partition."""
import argparse
from pathlib import Path
import re


def check_boot(log, require_input):
    missing = []

    def check(label, passed):
        print(f"{'PASS' if passed else 'FAIL'}  {label}")
        if not passed:
            missing.append(label)

    def found(pattern):
        return re.search(pattern, log, re.MULTILINE) is not None

    check('single boot', log.count('Booting Linux on physical CPU') == 1)
    check('Linux and CPUs', 'CPH2201 initramfs PID 1: Linux 7.4.0-reno5pro CPUs 0-7' in log)
    check('Bash, uname and dmesg', found(r'CPH2201 Bash/uname/dmesg status 0$'))
    check('display', '8 Tux matches' in log and 'frame done 1' in log and
          found(r'[1-9]\d* console frames sent') and 'stopping refresh' not in log and
          'DSI refresh stopped' not in log)
    check('CPU power-down on all cores', all(
        found(rf'CPH2201 cpu{cpu} cpu-off-[lb] entries [1-9]\d* rejected \d+$')
        for cpu in range(8)))
    for cpu in (0, 4):
        match = re.search(rf'CPH2201 policy{cpu} verified (\d+)-(\d+) kHz '
                          r'governor schedutil transitions ([1-9]\d*)$', log, re.MULTILINE)
        check(f'CPU{cpu} cluster clock transitions', match is not None and
              0 < int(match[1]) < int(match[2]) and int(match[3]) >= 2)
        check(f'CPU{cpu} cluster cooling device', f'/type cpufreq-cpu{cpu}' in log)
    sensors = set(re.findall(r'CPH2201 thermal_zone(\d+)/type (?:little|big)-cpu[0-3]-thermal', log))
    bound = set(re.findall(r'CPH2201 thermal_zone(\d+)/cdev0_trip_point 0$', log, re.MULTILINE))
    check('CPU thermal maps', len(sensors) == 8 and sensors <= bound)
    check('unused power domain shutdown enabled',
          'PM: genpd: Disabling unused power domains' in log)
    check('G77 identification', 'CPH2201 Panfrost product 0x9080 shader mask 0x660067' in log)
    check('GPU runtime suspend', 'CPH2201 Panfrost runtime suspended' in log)
    check('GPU timestamp', 'CPH2201 Panfrost buffer and timestamp passed' in log)
    check('GPU job after suspend', found(r'CPH2201 Panfrost runtime suspended[\s\S]*'
                                          r'CPH2201 Panfrost WRITE_VALUE passed$'))
    for driver, count in [('mt6360-regulator', 1), ('mt6360-adc', 1),
                          ('mtk-power-controller', 1), ('mtk-mmsys', 1),
                          ('mtk-dvfsrc', 1), ('emi-icc-mt6885', 1),
                          ('clk-mt6893-mm', 1), ('mtk-smi-common', 1),
                          ('mtk-smi-larb', 2), ('clk-mt6893-aud', 1),
                          ('mt8192-audio', 1), ('mt6885-mt6359', 1)]:
        devices = set(re.findall(rf'CPH2201 {re.escape(driver)} bound to (\S+)', log))
        check(f'{driver} binding', len(devices) == count)
    check('PCM registration', 'card0/id mt6885mt6359' in log and
          'playback 1' in log and 'capture 1' in log)
    check('Samsung touch registration', 'name Samsung S6SY792' in log)
    check('RTC', found(r'rtc0/date 20\d\d-\d\d-\d\d'))
    check('battery telemetry', all(found(rf'bq28z610-0/{attr} -?\d+')
                                   for attr in ('capacity', 'voltage_now', 'temp')))
    zones = set(re.findall(r'CPH2201 thermal_zone(\d+)/temp -?\d+', log))
    check('thermal zones', len(zones) >= 17)
    check('UFS enumeration', all(f'sd{lun}/device/model KLUEG8UHDB-C2D1' in log
                                  for lun in 'abc'))
    for event in ('touch press', 'volume up', 'volume down'):
        if require_input or f'CPH2201 {event} received' in log:
            check(event, f'CPH2201 {event} received' in log)
        else:
            print(f'SKIP  {event} (no event recorded)')
    check('no kernel crash', not found(r'Kernel panic|Oops:|BUG:|WARNING: CPU:'))
    check('return to LK', "Restarting system with command 'bootloader'" in log)
    return not missing


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--require-input', action='store_true',
                        help='require a tap and both volume keys during this boot')
    args = parser.parse_args()
    raise SystemExit(not check_boot(args.log.read_text(), args.require_input))
