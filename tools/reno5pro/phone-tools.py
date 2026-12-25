#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Copy the phone's Termux commands and their ELF dependencies into a cache."""
from pathlib import Path
import re
import subprocess as sp

work = Path(__file__).resolve().parents[3] / '.work'
root = work / 'phone-tools'
serial = (work / 'device/serial').read_text().strip()
termux = '/data/data/com.termux/files/usr'
bionic = '/apex/com.android.runtime/lib64/bionic'
libs = [termux + '/lib', bionic, '/system/lib64']
visited = set()


def pull(name, dirs, dest):
    path = root / dest / name
    if path in visited:
        return
    visited.add(path)
    if not path.exists():
        path.parent.mkdir(parents=True, exist_ok=True)
        for directory in dirs:
            data = sp.check_output(['adb', '-s', serial, 'exec-out', 'su', '-c',
                                    'cat ' + directory + '/' + name])
            if data.startswith(b'\x7fELF\x02\x01'):
                break
        else:
            raise ValueError('Missing ELF file on phone: ' + name)
        path.write_bytes(data)
        path.chmod(0o755)
        print(path.relative_to(root), directory, len(data))
    info = sp.check_output(['readelf', '-hd', path], text=True)
    if 'AArch64' not in info:
        raise ValueError('Unexpected architecture: ' + str(path))
    for lib in re.findall(r'\(NEEDED\).*?\[([\w.+-]+)\]', info):
        pull(lib, libs, 'system/lib64')


pull('linker64', ['/apex/com.android.runtime/bin'], 'system/bin')
for tool in ['bash', 'uname', 'dmesg']:
    pull(tool, [termux + '/bin'], 'bin')
