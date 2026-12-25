# OPPO Reno5 Pro 5G on Linux 7.4

This is a RAM-only boot target for the unlocked CPH2201, project 20255,
MT6889Z/CZA. LK boots the kernel directly. Use this build only on this
model. The firmware's root compatible string identifies an entire SoC
family, and the board configuration assumes the CPH2201 memory map.

## Run the existing images

Start in rooted Android with USB debugging authorized. The tools below
use the verified original boot backup already in this workspace. Use a
trusted host and cable. The USB console provides an unauthenticated root
shell, and power management and charging are incomplete.

```bash
cd /mnt/kernelstuff/project-mainline
T=linux-7.4/tools/reno5pro
bash "$T/test.sh" test
```

The test checks the model, serial, backup, live boot hash, image digest,
unlock state and boot partition size. It reboots to LK and flashes **boot**.
The timed image requests LK fastboot 45 seconds after binding USB. The
image remains on the boot partition until you restore Android. If the
kernel stalls before PID 1, the timer cannot run. Keep a working way to
enter fastboot with the hardware buttons. Leave recovery untouched.

Use a second terminal on the Arch Linux host. The optional watcher reports
the ACM device path and the result of the automatic command check.

```bash
cd /mnt/kernelstuff/project-mainline
python3 linux-7.4/tools/reno5pro/watch.py 90 &
# Wait for the watcher to show the port. Substitute its path if different.
sudo picocom -b 115200 /dev/ttyACM0
```

At the Bash prompt press Enter if needed, then run the following commands.

```bash
uname -a
dmesg
exit
```

Bash exit requests fastboot. Once the phone is in fastboot, restore the
previous Android installation from the verified boot partition backup.

```bash
bash "$T/restore.sh"
adb wait-for-device
adb shell su -c 'sha256sum /dev/block/by-name/boot'
cat .work/device/original-boot.sha256
```

For an untimed shell, use the same procedure with `bash "$T/test.sh" shell`.
Confirm serial access with the timed image first. If USB setup fails, PID 1
requests the bootloader even on the shell build. There is no ADB daemon,
launcher, network stack configuration or mounted Android filesystem.

## Build from the project directory

Use the supplied `linux-7.4/` tree, `clang/bin/` toolchain, stock `boot.img`
and matching `AIK/AIK-Linux/split_img/boot.img-dtb`. The build uses native
kernel build tools, GNU binutils, Python 3, cpio, gzip, OpenSSL, avbtool,
Android platform tools and the host vt100 terminfo entry. Run as a normal
user. The build scripts keep temporary files and cached inputs in `.work/`.

On a **new** workspace only, run `bash linux-7.4/tools/reno5pro/backup.sh` from rooted
Android. It saves the exact installed boot partition, its digest, the
serial and the live FDT. It refuses to overwrite an existing snapshot.
Keep this directory safe. The supplied stock image is a packaging template
and differs from the phone's installed kernel.

```bash
cd /mnt/kernelstuff/project-mainline
T=linux-7.4/tools/reno5pro
bash "$T/build.sh" test
bash "$T/build.sh" shell
```

Each build replaces its corresponding image and checksum in `out/`.
The first build copies Bash, uname and dmesg from the phone's Termux
installation, with its 64-bit Android linker and shared libraries. Later
builds can use the cached files offline. A small static PID 1 mounts the
virtual filesystems, checks `uname -a && dmesg >/dev/null` in Bash and
attaches an interactive Bash to ttyGS0. The Android suffix in uname comes
from the phone's userspace tools. No Android userspace services start.

The packer preserves the supplied v2 header layout and DT table for LK,
sets the arm64 text offset to 0x80000 for this image, and signs a 32 MiB
boot image with a local development key. The build checks the DTB against
the embedded copy, runs the actual FDT conversion against the saved LK
tree and verifies the AVB footer. Keep the key, backups, raw expdb data,
phone binaries and generated images private.

## Display and hardware results

The OPPO 4.19 tree and Chopin Linux 7.3.3 at `db705ec9e` were used as
references. The CPH2201 handoff check matched all 30 fixed reservations,
DRAM ranges and initrd bounds. Linux saw 12 GiB of RAM and brought all
eight CPUs online. Boot 17 ran Bash, uname and dmesg successfully and
returned to LK after sending 30 console frames. The original Android boot
partition was restored and verified against the saved SHA-256 digest.

On the Samsung ANA6705, LK reports the start of the reserved framebuffer
at `0x77110000` and leaves two 540-pixel overlays reading the third page
at `0x784fc000` and `0x784fc870`. Each row occupies 4352 bytes. The screen
holds its previous frame until a DSI memory write. The refresh driver
checks the inherited display state and schedules a transfer after VT
updates, using display mutex 0 at `0x14117000`. It leaves LK's panel,
clock and compression settings in place. This console does not handle
arbitrary mmap updates, modesetting, suspend or panel power cycling.

The fourth boot visibly replaced the OPPO splash. Framebuffer readback
matched eight 80 by 80 Tux logos and showed text beneath them. The check
starts at 2166136261, XORs each opaque ARGB pixel into the accumulator,
then multiplies by 16777619 modulo 2^32. The expected value for each copy
of `drivers/video/logo/logo_linux_clut224.ppm` is `0x642ef53e`. The font is
Terminus 16 by 32. The VT displays kernel messages and the initramfs check
result. Bash input is on USB serial.

## Boot 17 hardware checks

The timed image had SHA-256
`959a07aee8242c387dc0d8fe9c2122005ca4720e19d5fc81cc1fc5678b3df4b0`.
The untimed shell image was verified offline. USB ACM enumerated on the
Arch host. Interactive USB input remains unverified.

* A tap and both volume keys generated input events. The RTC, battery
  gauge, USB voltage and thermal sensors returned readings.
* UFS enumerated three logical units including the 256 GB user unit.
  These checks do not mount filesystems or test writes.
* Panfrost reported product 0x9080 with shader mask 0x660067. After
  runtime suspend, the GPU timestamp advanced and a WRITE_VALUE job
  wrote the expected pattern into a private buffer. Only the timed
  image submits this job. Mesa rendering remains untested.
* All eight cores entered their PSCI power-down states. Linux enabled
  unused power domain shutdown. The clock driver reads the CPU and CCI
  dividers set by LK. CPU, GPU and DRAM frequency scaling remain inactive.
  Keep unused clocks and regulators on while supplies are incomplete.
* The MT6885 and MT6359 sound card registered playback and capture with
  238 controls. Speaker output and microphone capture remain untested.

LK places the kernel at 0x40080000, which produces a nonfatal alignment
warning. Charging and system suspend are incomplete. Use this target for
short, attended tests.

## Collect a console after returning to Android

LK saves the reserved log window in expdb on warm reboot. With the phone
back in rooted Android, save a new snapshot and extract only the kernel
log. Optionally pass an older dump as a second argument to exclude stale
records. The extractor expects a complete 20 MiB snapshot.

```bash
umask 077
snapshot=$(mktemp .work/device/expdb.XXXXXXXX)
adb -s "$(cat .work/device/serial)" exec-out su -c 'cat /dev/block/by-name/expdb' >"$snapshot"
python3 "$T/extract-log.py" "$snapshot" > "$snapshot.log"
python3 "$T/check-boot.py" --require-input "$snapshot.log"
```

For the full timed check, tap the screen and press both volume keys after
hardware detection. Omit `--require-input` to skip missing manual events.
