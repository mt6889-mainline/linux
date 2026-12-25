#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Extract a Reno5 Pro kernel console from an expdb snapshot, excluding LK data."""
from pathlib import Path
import re
import sys

blob = Path(sys.argv[1]).read_bytes()
assert len(blob) == 20 * 1024 * 1024, 'partial expdb read'
prior = Path(sys.argv[2]).read_bytes() if len(sys.argv) == 3 else b''
found = []
for match in re.finditer(rb'\[    0\.000000\] Booting Linux on physical CPU', blob):
    start = match.start()
    if b'Linux version 7.4.0-reno5pro' not in blob[start:start+512]:
        continue
    lines = []
    for line in blob[start:start+0xf800].split(b'\n'):
        if not re.match(rb'^\[ *[0-9]+\.[0-9]{6}\] ', line):
            break
        lines.append(line)
        if b'reboot: Restarting system' in line:
            break
    log = b'\n'.join(lines) + b'\n'
    if prior[start:start+len(log)] != log:
        found.append(log)
if not found:
    sys.exit('No new Reno5 Pro Linux console found')
sys.stdout.buffer.write(b'\n'.join(found))
