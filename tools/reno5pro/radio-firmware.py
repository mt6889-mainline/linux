#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Stage just the CPH2201 firmware and radio calibration for a local initramfs."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

DEVICE = Path('.work/device')
CACHE = DEVICE / 'radio-firmware'
NV = '/mnt/vendor/nvdata/APCFG/APRDEB/'
BOARD = 'mediatek/mt6885/'
FILES = {name: '/vendor/firmware/' + name for name in (
    'conninfra.cfg', 'BT_FW.cfg', 'WIFI_RAM_CODE_soc3_0_1_1.bin',
    'soc3_0_patch_wmmcu_1_1_hdr.bin', 'soc3_0_ram_wmmcu_1_1_hdr.bin',
    'soc3_0_ram_wifi_1_1_hdr.bin', 'soc3_0_ram_mcu_1_1_hdr.bin',
    'soc3_0_ram_bt_1_1_hdr.bin',
)}
FILES['wifi.cfg'] = '/odm/etc/wifi/wifi.cfg'
FILES['txpowerctrl.cfg'] = '/odm/etc/wifi/txpowerctrl.cfg'
FILES[BOARD + 'WIFI'] = NV + 'WIFI'
FILES[BOARD + 'BT_Addr'] = NV + 'BT_Addr'


def collect():
    serial = (DEVICE / 'serial').read_text().strip()

    def read(command):
        return subprocess.check_output(['adb', '-s', serial, 'exec-out', 'su', '-c', command],
                                       timeout=20)

    if read('getprop ro.product.model').strip() != b'CPH2201':
        raise SystemExit('Expected a CPH2201 running the original Android installation')
    if CACHE.exists():
        raise SystemExit(f'Already collected. Move {CACHE} aside before replacing it.')
    with tempfile.TemporaryDirectory(dir=DEVICE) as work:
        tmp = Path(work) / 'radio-firmware'
        tmp.mkdir()
        (tmp / 'serial').write_text(serial)
        for name, remote in FILES.items():
            if name == BOARD + 'BT_Addr':
                # Only the display-order controller address is needed from the NV record.
                command = 'head -c 6 ' + remote
                digest = read(command + ' | sha256sum')
            else:
                command = 'cat ' + remote
                digest = read('sha256sum ' + remote)
            data = read(command)
            if not data or not digest.startswith(hashlib.sha256(data).hexdigest().encode() + b' '):
                raise SystemExit(f'Phone readback failed for {name}')
            if name == BOARD + 'BT_Addr':
                if len(data) != 6 or data in (bytes(6), b'\xff' * 6):
                    raise SystemExit('Invalid controller address')
            if name == BOARD + 'WIFI' and len(data) != 6146:
                raise SystemExit('Unexpected CPH2201 WLAN calibration size')
            dest = tmp / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
        (tmp / 'SHA256SUMS').write_text(''.join(
            f'{hashlib.sha256((tmp / name).read_bytes()).hexdigest()}  {name}\n'
            for name in FILES))
        tmp.rename(CACHE)
    print(f'Collected {len(FILES)} radio files from the selected CPH2201')


def install(root):
    if not root.is_dir() or root.resolve().parent != Path('.work').resolve():
        raise SystemExit('Expected a project ramdisk directory')
    if not CACHE.is_dir():
        raise SystemExit('First run python3 reno5pro/radio-firmware.py collect in Android')
    if (CACHE / 'serial').read_text() != (DEVICE / 'serial').read_text().strip():
        raise SystemExit('Calibration belongs to a different handset')
    checks = (CACHE / 'SHA256SUMS').read_text().splitlines()
    if len(checks) != len(FILES):
        raise SystemExit('Incomplete radio firmware manifest')
    fw = root / 'usr/lib/firmware'
    for name, check in zip(FILES, checks):
        data = (CACHE / name).read_bytes()
        if check != f'{hashlib.sha256(data).hexdigest()}  {name}':
            raise SystemExit(f'Invalid cached radio file {name}')
        dest = fw / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
    shutil.copyfile(fw / 'BT_FW.cfg', fw / 'bt.cfg')
    print('Verified CPH2201 radio firmware and calibration')


if __name__ == '__main__':
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='cmd', required=True)
    commands.add_parser('collect')
    commands.add_parser('install').add_argument('root', type=Path)
    args = parser.parse_args()
    if args.cmd == 'collect':
        collect()
    else:
        install(args.root)
