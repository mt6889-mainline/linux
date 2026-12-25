#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Report the CPH2201 gadget and serial port without opening the console."""
from pathlib import Path
import sys
import time


def find_gadget():
    for usb in Path('/sys/bus/usb/devices').glob('*'):
        try:
            fields = ['idVendor', 'idProduct', 'serial', 'manufacturer', 'product']
            values = [(usb / f).read_text().strip() for f in fields]
        except OSError:
            continue
        if values[:3] != ['0525', 'a4a7', 'CPH2201']:
            continue
        ports = [str(dev) for dev in Path('/dev').glob('ttyACM*')
                 if usb.resolve() in (Path('/sys/class/tty') / dev.name).resolve().parents]
        return ' '.join(values[3:] + ports)
    return 'CPH2201 gadget absent'


previous = None
deadline = time.monotonic() + (int(sys.argv[1]) if len(sys.argv) > 1 else 90)
while time.monotonic() < deadline:
    state = find_gadget()
    if state != previous:
        print(time.strftime('%T'), state, flush=True)
        previous = state
    time.sleep(0.2)
