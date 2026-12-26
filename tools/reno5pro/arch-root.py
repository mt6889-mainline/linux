#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Assemble a small, signed Arch Linux ARM userspace without host root."""
import argparse
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import sys

CACHE = Path('.work/arch/pkgs').resolve()
MIRROR = 'https://ca.us.mirror.archlinuxarm.org/aarch64'
SIGNER = '68B3537F39A313B3E574D06777193F152BDBE6A6'
COMMANDS = '''bash uname dmesg cat ls cp mv rm mkdir base64 dd df sleep head tail cut
              tee tr stty sync od seq readlink env ln mtools mcopy mdir mformat mdel'''.split()


def fetch(name):
    path = CACHE / name
    if not path.exists():
        repo = 'extra' if name.startswith('mtools-') else 'core'
        tmp = path.with_suffix(path.suffix + '.part')
        subprocess.run(['curl', '-fsSL', '--retry', '2', '--max-time', '180',
                        '-o', tmp, f'{MIRROR}/{repo}/{name}'], check=True)
        tmp.replace(path)
    return path


def stage(root, radios):
    CACHE.mkdir(parents=True, exist_ok=True)
    key = CACHE.parent / 'builder.gpg'
    for line in Path(__file__).with_suffix('.sha256').read_text().splitlines():
        digest, name = line.split()
        if name.startswith('wireless-regdb-') and not radios:
            continue
        pkg = fetch(name)
        if hashlib.sha256(pkg.read_bytes()).hexdigest() != digest:
            sys.exit(f'Wrong package hash for {name}')
        if name.startswith('archlinuxarm-keyring-'):
            public = subprocess.check_output(['bsdtar', '-xOf', pkg,
                                              'usr/share/pacman/keyrings/archlinuxarm.gpg'])
            key.write_bytes(subprocess.check_output(['gpg', '--no-options', '--batch',
                                                     '--dearmor'], input=public))
            continue
        status = subprocess.check_output(['gpgv', '--keyring', key, '--status-fd=1',
                                          fetch(name + '.sig'), pkg], text=True)
        if f'[GNUPG:] VALIDSIG {SIGNER} ' not in status:
            sys.exit(f'Unexpected package signer for {name}')
        subprocess.run(['bsdtar', '-xf', pkg, '-C', root, '--no-same-owner',
                        '--exclude', '.*'], check=True)


def install(root, dest, radios):
    binaries = dest / 'usr/bin'
    libs = dest / 'usr/lib'
    binaries.mkdir(parents=True)
    libs.mkdir()
    for obj in ['bin', 'lib', 'etc/passwd', 'etc/group', 'etc/arch-release', 'usr/lib/os-release']:
        shutil.copy2(root / obj, dest / obj, follow_symlinks=False)
    (dest / 'etc/os-release').symlink_to('../usr/lib/os-release')
    (binaries / 'sh').symlink_to('bash')
    shutil.copy2(root / 'usr/share/terminfo/v/vt100', dest / 'etc/terminfo/v')
    if radios:
        firmware = Path('usr/lib/firmware')
        (dest / firmware).mkdir()
        for name in ['regulatory.db', 'regulatory.db.p7s']:
            shutil.copy2(root / firmware / name, dest / firmware / name)
    # mtools loads its DOS code page through iconv at run time.
    gconv = root / 'usr/lib/gconv'
    (libs / 'gconv/gconv-modules.d').mkdir(parents=True)
    for name in ['gconv-modules', 'gconv-modules.d/gconv-modules-extra.conf',
                 'IBM850.so', 'UTF-16.so']:
        shutil.copy2(gconv / name, libs / 'gconv' / name)
    queue = [Path('usr/bin') / cmd for cmd in COMMANDS]
    while queue:
        obj = queue.pop()
        if (dest / obj).exists():
            continue
        src = (root / obj).resolve(strict=True)
        src.relative_to(root)
        elf = subprocess.check_output(['readelf', '-Whd', src], text=True)
        if not re.search(r'Machine:\s+AArch64', elf):
            sys.exit(f'Not AArch64 ELF: {obj}')
        shutil.copy2(src, dest / obj)
        for name in re.findall(r'\(NEEDED\).*?\[(.*?)\]', elf):
            queue.append(Path('usr/lib') / name)


if __name__ == '__main__':
    import tempfile
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dest', type=Path)
    parser.add_argument('--radios', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir='.work') as directory:
        root = Path(directory).resolve()
        stage(root, args.radios)
        install(root, args.dest, args.radios)
