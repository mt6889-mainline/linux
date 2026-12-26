#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check one extracted CPH2201 console. Never open the phone or a partition."""
import argparse
from pathlib import Path
import re


def check_boot(log, require_input, require_s2idle=False, require_arch=False, require_kms=False,
               require_audio=False, require_sensors=False, require_radios=False,
               require_wifi_scan=False):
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
    if require_arch:
        check('Arch Linux ARM userspace', found(r'CPH2201 Arch Linux ARM Bash [0-9]') and
              found(r'Linux \(none\) 7\.4\.0-reno5pro .* aarch64 GNU/Linux$'))
        check('USB transfer disk and gadget', 'CPH2201 USB RAM disk ready (timed)' in log and
              'CPH2201 11201000.usb/current_speed high-speed' in log and
              'CPH2201 11201000.usb/state configured' in log)
    if 'white:flash-' in log or require_arch:
        check('both torch channels registered and off', all(
            found(rf'CPH2201 white:flash-{channel}/{attr} {value}$')
            for channel in (1, 2) for attr, value in [('max_brightness', 2), ('brightness', 0)]))
    v2 = 'mediatek-drm-v2 14116000.display: DRM clients ready' in log
    continuous = v2 and 'CPH2201 continuous display test' in log
    kms = v2 or require_kms or 'Initialized mt6885-dsi' in log
    if v2:
        frame = 'mtk-dsi 1400e000.dsi: first DSI frame done interrupt'
        cadence = 'mtk-dsi 1400e000.dsi: panel TE 60 Hz over 30 intervals'
        phases = log.split('PM: suspend entry (s2idle)')
        check('v2 framebuffer and panel', '8 Tux matches' in log and
              'fb0: mediatekdrmfb frame buffer device' in log and cadence in phases[0])
        check('DSI frame on each enable', all(phase.count(frame) == 1 for phase in phases) and
              not found(r'vblank wait timed out|buffer underrun|cmdq timeout'))
        post_video = 'CPH2201 checking display after video PM'
        repeat = continuous and post_video in log
        if repeat or 'CPH2201 checking DRM vblank' in log:
            samples = re.findall(r'DRM vblank (\d+) intervals in (\d+) us', log)
            expected = 2 if continuous and not repeat else 3
            check('active DRM vblank at 60 Hz', len(samples) == expected and
                  len(samples) == log.count('CPH2201 checking DRM vblank') and
                  all(int(us) and 57 <= int(n) * 1e6 / int(us) <= 63 for n, us in samples))
        check('no long TE gap', 'panel TE gap' not in log)
        levels = re.findall(r'ana6705/actual_brightness (\d+)', phases[-1])
        if continuous:
            if repeat:
                prior, _, later = log.partition(post_video)
                cycles_log = prior.partition('CPH2201 testing three video PM cycles')[2]
                check('active display after video power cycles',
                      cycles_log.count('video clock 17800000 suspended') == 3 and
                      'ana6705/actual_brightness ' in later and
                      'CPH2201 DRM vblank ' in later and 'CPH2201 KMS DSI 1080x2400 ' in later)
            readings = 3 if repeat else 2
            check('continuous display without blanking tests', len(phases) == 1 and
                  'ANA6705 brightness 400' not in log and
                  levels == readings * re.findall(r'ana6705/brightness ([1-9]\d*)', log) and
                  len(levels) == readings)
        else:
            check('v2 backlight submission', 'ANA6705 brightness 400 and 640 submitted' in phases[-1]
                  and 'backlight request failed' not in log)
            if levels or require_s2idle:
                check('panel brightness readback', levels == ['400', '640'])
        if require_s2idle or len(phases) > 1:
            check('v2 refresh after resume', len(phases) >= 2 and
                  cadence in phases[-1].partition('PM: suspend exit')[2])
        check('v2 display command mailbox',
              'mtk_cmdq_mbox 10228000.mailbox: register mailbox successfully' in log)
        check('v2 display larbs', all(
            f'mtk-smi-larb-legacy 1411{i}000.smi-larb: Succeed to get smi-comm dev' in log
            for i in (8, 9)))
    else:
        if kms:
            check('DSI backlight command and restore', 'ANA6705 brightness command complete' in log and
                  'CPH2201 ANA6705 DCS brightness 400 to 640 passed' in log)
        check('display', '8 Tux matches' in log and 'frame done 1' in log and
              found(r'[1-9]\d* (?:console|DRM) frames sent') and 'stopping refresh' not in log and
              'DSI refresh stopped' not in log)
        frames = re.search(r' (\d+) (?:console|DRM) frames sent, (\d+) GCE completions$', log, re.MULTILINE)
        check('DSI completion interrupts', frames is not None and int(frames[1]) >= 5 and
              frames[1] == frames[2] and 'using polling' not in log)
    check('unused clock shutdown', 'clk: Disabling unused clocks' in log and
          'clk_ignore_unused' not in log)
    check('default suspend-to-idle', 'CPH2201 sleep modes [s2idle]' in log)
    check('CPU power-down on all cores', all(
        found(rf'CPH2201 cpu{cpu} cpu-off-[lb] entries [1-9]\d* rejected \d+$')
        for cpu in range(8)))
    for cpu in (0, 4):
        match = re.search(rf'CPH2201 policy{cpu} verified (\d+)-(\d+) kHz '
                          r'governor schedutil transitions ([1-9]\d*)$', log, re.MULTILINE)
        check(f'CPU{cpu} cluster clock transitions', match is not None and
              0 < int(match[1]) < int(match[2]) and int(match[3]) >= 2)
        check(f'CPU{cpu} cluster cooling device', f'/type cpufreq-cpu{cpu}' in log)
    if 'CPH2201 checking intermediate CPU rate' in log:
        for cpu, khz, rail, uv in [(0, 1343249, '6_vbuck3', 812500), (4, 547499, '6_vbuck1', 650000)]:
            check(f'CPU{cpu} intermediate operating point',
                  f'CPH2201 policy{cpu} intermediate {khz} kHz' in log and
                  f'CPH2201 intermediate {rail} selector {uv} uV' in log)
    if '6_vbuck3 selector' in log or 'vsram_proc2 1031250' in log:
        check('little CPU supply scaling', all(
            f'CPH2201 {gov} 6_vbuck3 selector {uv} uV' in log
            for gov, uv in [('powersave', 800000), ('performance', 931250)]) and
            log.count('CPH2201 vsram_proc2 1031250 uV enabled') >= 2)
    sensors = set(re.findall(r'CPH2201 thermal_zone(\d+)/type (?:little|big)-cpu[0-3]-thermal', log))
    bound = set(re.findall(r'CPH2201 thermal_zone(\d+)/cdev0_trip_point 0$', log, re.MULTILINE))
    check('CPU thermal maps', len(sensors) == 8 and sensors <= bound)
    check('unused power domain shutdown enabled',
          'PM: genpd: Disabling unused power domains' in log)
    check('RTC alarm', 'CPH2201 RTC alarm interrupt received' in log)
    sleep = log.split('CPH2201 device suspend test returned')
    if continuous and not require_s2idle:
        print('SKIP  device suspend and resume (continuous display test)')
    else:
        check('device suspend and resume', len(sleep) == 2 and
              'PM: suspend exit' in sleep[0] and not found(r'PM: .*failed|CPH2201 .*suspend test failed'))
    if require_s2idle or 'CPH2201 s2idle' in log:
        wake = re.search(r'PM: suspend entry \(s2idle\)[\s\S]*?PM: suspend exit[\s\S]*?'
                         r'CPH2201 s2idle RTC wake after (\d+) ms IRQ ([1-9]\d*)$',
                         sleep[-1], re.MULTILINE)
        check('suspend-to-idle and RTC wake', len(sleep) == 2 and wake is not None and
              3000 <= int(wake[1]) <= 7000 and 's2idle wake check failed' not in log)
    else:
        print('SKIP  suspend-to-idle (use TEST_S2IDLE=1 for the timed image)')
    sensors = set(re.findall(r'CPH2201 thermal_zone(\d+)/type gpu[01]-thermal', log))
    check('GPU cooling device and thermal maps', '/type devfreq-13000000.gpu' in log and
          len(sensors) == 2 and sensors <= bound)
    before, marker, after = log.partition('CPH2201 checking post-cleanup devices')
    check('unused regulator shutdown', bool(marker) and 'regulator_ignore_unused' not in log and
          'Not disabling unused regulators' not in log and found(r': disabling$'))
    check('power controller without sequencing errors', not found(
        r'mtk-power-controller .*?(?:failed|undefined domain|default off power domain|'
        r'timed out|firmware left domain off)|failed to restore MDP bus clocks|'
        r'(?:mdp|venc|vdec)_sel already (?:disabled|unprepared)'))
    if 'CPH2201 checking video clocks' in log:
        times = re.findall(r'\[\s*(\d+\.\d+)\] (?:clk: Disabling unused clocks|'
                           r'PM: genpd: Disabling unused power domains|ALSA device list:)', log)
        check('clock and power cleanup without stalls', len(times) == 3 and
              0 <= float(times[-1]) - float(times[0]) < 1 and
              not found(r'(?:bus protection(?: release)?|SRAM power (?:up|down)|power off) failed:'))
    cycles = 3 if 'CPH2201 testing three video PM cycles' in after else 1

    def cycled(kind, base):
        states = re.findall(rf'CPH2201 video {kind} {base} (\w+)', after)
        return states == ['resumed', 'suspended'] * cycles

    dual_smi = 'CPH2201 checking video larbs on MM and MDP' in log or '1f002000.smi-common' in log
    if 'CPH2201 checking video larbs' in log:
        larbs = ('1600d000', '1602e000', '17010000', '17810000')
        if dual_smi:
            check('MDP clock controller',
                  'CPH2201 clk-mt6893-mdp bound to 1f000000.clock-controller' in log)
        check('codec SMI bindings', all(
            f'CPH2201 mtk-smi-larb-legacy bound to {base}.smi-larb' in log for base in larbs))
        check('codec SMI initially idle', all(
            f'CPH2201 video larb {base} suspended' in before for base in larbs))
        check('codec SMI resume and return to idle', 'video larb cycle failed' not in after and
              not found(r'\[SMI\]larb:[4578], suspend but busy|Error: larb\([4578]\) ref count') and
              all(cycled('larb', base) for base in larbs))
    if 'CPH2201 cycling video clocks' in after or cycles > 1:
        check('codec clock resume and return to idle', 'video clock cycle failed' not in after and
              all(cycled('clock', base)
                  for base in ('1600f000', '1602f000', '17000000', '17800000')))
        if v2:
            check('v2 display initialization', not found(
                r'read ccorr_\w+ failed|get pure_clr error|get pwm cust info fail|'
                r'debugfs_create_file cmdq-log-feature failed|no session for CRTC0'))
    for phase, part in [('initial', before), ('post-cleanup', after)]:
        if 'CPH2201 checking video clocks' in log:
            check(f'{phase} codec clock controllers idle', all(
                f'CPH2201 video clock {base} suspended' in part
                for base in ('1600f000', '1602f000', '17000000', '17800000')))
        if kms:
            check(f'{phase} active DSI mode', re.search(
                r'CPH2201 KMS DSI 1080x2400 clock 163530 kHz fb [1-9]\d*$', part, re.MULTILINE))
        check(f'{phase} battery current',
              re.search(r'bq28z610-0/current_now -?\d+$', part, re.MULTILINE) is not None)
        check(f'{phase} MP2650 state and limits',
              re.search(r'mp2650/status (Charging|Not charging|Full)$', part, re.MULTILINE)
              and all(re.search(rf'mp2650/{prop} \d+$', part, re.MULTILINE) for prop in
                      ('input_current_limit', 'constant_charge_current', 'charge_term_current')))
        check(f'{phase} G77 identification',
              'CPH2201 Panfrost product 0x9080 shader mask 0x660067' in part)
        jobs = part.partition('CPH2201 Panfrost runtime suspended')[2]
        check(f'{phase} GPU runtime suspend and timestamp',
              'CPH2201 Panfrost buffer and timestamp passed' in jobs)
        check(f'{phase} GPU jobs after suspend', jobs.count('Panfrost WRITE_VALUE passed') >= 3
              and not re.search(r'CPH2201 (?:Panfrost|GPU) .*failed', part))
        scaled = '7_vbuck1 selector' in log or 'GPU performance target 836000000' in log
        peak = 836000000 if scaled else 675000000
        for governor, target in [('performance', peak), ('powersave', 350000000)]:
            if scaled:
                uv = 750000 if governor == 'performance' else 625000
                check(f'{phase} GPU {governor} supplies',
                      f'CPH2201 {governor} 7_vbuck1 selector {uv} uV' in jobs and
                      f'CPH2201 {governor} vsram_others selector 750000 uV' in jobs)
            rate = re.search(rf'CPH2201 GPU {governor} target {target} Hz clock (\d+) Hz$',
                             jobs, re.MULTILINE)
            check(f'{phase} GPU {governor} clock', rate is not None and
                  abs(int(rate[1]) - target) <= 1000)
    if '6_vbuck3 selector' in log:
        for rail in ('6_vbuck1', '6_vbuck3', 'vsram_proc1', 'vsram_proc2'):
            check(f'post-cleanup CPU supply {rail}',
                  re.search(rf'CPH2201 {rail} [1-9]\d* uV enabled$', after, re.MULTILINE))
    for rail, uv in [('vdram1', 600000), ('vdram2', 1800000), ('vmc', 3000000),
                     ('vufs', 1800000), ('vemc_1', 3000000)]:
        check(f'post-cleanup {rail}', f'CPH2201 {rail} {uv} uV enabled' in after)
    check('post-cleanup UFS and gauge', all(f'sd{lun}/device/model KLUEG8UHDB-C2D1' in after
                                             for lun in 'abc') and
          re.search(r'bq28z610-0/voltage_now [1-9]\d+', after) is not None)
    for driver, count in [('mt6360-regulator', 1), ('mt6360-adc', 1),
                          ('mtk-power-controller', 1), ('mtk-mmsys', 1), ('mtk_cmdq', 1),
                          ('mtk-dvfsrc', 1), ('emi-icc-mt6885', 1),
                          ('clk-mt6893-mm', 1), ('mtk-smi-common', 1),
                          ('mtk-smi-larb', 2), ('clk-mt6893-aud', 1),
                          ('mt8192-audio', 1), ('mt6885-mt6359', 1)]:
        if driver == 'mtk-smi-common' and dual_smi:
            count = 2
        if v2 and driver in ('mtk_cmdq', 'mtk-smi-larb'):
            continue
        devices = set(re.findall(rf'CPH2201 {re.escape(driver)} bound to (\S+)', log))
        check(f'{driver} binding', len(devices) == count)
    check('PCM registration', 'card0/id mt6885mt6359' in log and
          'playback 1' in log and 'capture 1' in log)
    if require_audio or 'CPH2201 checking MT6359 capture path' in log:
        frames = re.search(r'CPH2201 MT6359 capture state 3 frames (\d+)$', after, re.MULTILINE)
        check('MT6359 capture DMA', frames and 0 < int(frames[1]) < 8192 and
              'capture failed' not in after and 'capture route restore failed' not in after)
        check('MT6359 capture power cycle', re.search(
            r'CPH2201 capture vaud18 state enabled[\s\S]*?CPH2201 idle vaud18 state disabled', after))
    if require_sensors or 'CPH2201 NanoHub ' in log:
        check('SCP and sensor FIFO', 'LK SCP ready' in log and
              'NanoHub initialized, sensor FIFO configured' in log)
        for sensor, count in [('accel', 3), ('anglvel', 3), ('magn', 3), ('illuminance_raw', 1)]:
            pattern = rf'CPH2201 NanoHub {sensor}((?: -?\d+){{{count}}})$'
            samples = re.findall(pattern, log, re.MULTILINE)
            check(f'NanoHub {sensor} samples', len(samples) == 2 and
                  (sensor != 'illuminance_raw' or all(int(v) >= 0 for v in samples)))
        check('sensor requests without errors', not found(
            r'CPH2201 NanoHub (read failed|unavailable)|mt6885-nanohub .* (failed|timeout)'))
    if (require_radios or require_wifi_scan or 'CPH2201 Wi-Fi ' in log or
            'CPH2201 Bluetooth ' in log):
        check('MT6885 connectivity', 'CPH2201 mtk_conninfra bound to 18000000.consys' in log)
        check('Connectivity bus sleep protection', not found(
            r'Polling AHB RX bus sleep protect turn (?:on|off) fail'))
        pool = re.search(r'AXI rings use (\d+) of (\d+) DMA bytes', log)
        check('Wi-Fi AXI DMA', pool and 0 < int(pool[1]) <= int(pool[2]) == 0xf20000)
        # A reset can recover wlan0 and print the ready marker after a WFSYS crash.
        firmware_ok = not found(
            r'Wi-Fi coredump summary|<(?:EXCEPTION|ASSERT)>\s*,\s*WFSYS\b|'
            r'<subsys>WFSYS</subsys>|update_driver_reset_status: [1-9]\d*\b|'
            r'\[MTK-WIFI\] wifi_reset_(?:start|end)\b')
        check('No Wi-Fi firmware exception or reset', firmware_ok)
        wifi = re.findall(r'CPH2201 Wi-Fi (.*)$', log, re.MULTILINE)
        cycles = 'testing three interface cycles' in wifi
        ready = 'wlan0 up nl80211 station driver ready'
        station = firmware_ok and ready in wifi and 'CPH2201 wlan bound to 18000000.wifi' in log
        check('Wi-Fi station and driver', station)
        if require_wifi_scan or cycles or 'CPH2201 Wi-Fi passive scan ' in log:
            scans = []
            events = []
            for line in wifi:
                scan = re.fullmatch(r'passive scan BSS 2\.4GHz ([0-9]{1,10}) 5GHz ([0-9]{1,10})',
                                    line)
                if scan:
                    scans.append(int(scan[1]) + int(scan[2]))
                events.append('scan' if scan else line)
            if cycles:
                expected = [ready, 'power save toggled and restored', 'scan', 'wlan0 returned down']
                sequence = events == ['testing three interface cycles'] + expected * 3
                check('Three Wi-Fi up, power save, scan and down cycles', sequence)
                check('Wi-Fi regulatory database', not found(
                    r'regulatory\.db.*(?:failed|malformed|invalid)|failed to load regulatory\.db'))
            else:
                sequence = events == [ready, 'scan']
            check('Wi-Fi reception on every passive scan', station and sequence and all(scans))
        check('Bluetooth HCI commands and calibration', found(
            r'CPH2201 Bluetooth hci0 version \d+ manufacturer \d+ ACL MTU [1-9]\d* address verified$'))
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
    parser.add_argument('--require-s2idle', action='store_true',
                        help='require an actual timed RTC wake after the device sleep test')
    parser.add_argument('--require-arch', action='store_true',
                        help='require Arch userspace and the timed USB storage gadget')
    parser.add_argument('--require-kms', action='store_true',
                        help='require active DSI scanout and normal brightness controls')
    parser.add_argument('--require-audio', action='store_true',
                        help='require capture DMA and VAUD18 power cycling')
    parser.add_argument('--require-sensors', action='store_true',
                        help='require two readings of each NanoHub sensor')
    parser.add_argument('--require-radios', action='store_true',
                        help='require Wi-Fi station and local Bluetooth HCI tests')
    parser.add_argument('--require-wifi-scan', action='store_true',
                        help='require a clean Wi-Fi startup and at least one passive scan result')
    args = parser.parse_args()
    raise SystemExit(not check_boot(args.log.read_text(), args.require_input, args.require_s2idle,
                                    args.require_arch, args.require_kms, args.require_audio,
                                    args.require_sensors, args.require_radios,
                                    args.require_wifi_scan))
