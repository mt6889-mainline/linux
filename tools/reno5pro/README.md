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

The timed image first checks the RTC and runs the kernel device suspend
self-test. To also enter suspend-to-idle before USB setup, build with
`TEST_S2IDLE=1 bash "$T/build.sh" test`. This sets an RTC wake alarm for
five seconds. The automatic return to fastboot requires a successful wake.
The shell image skips both sleep tests.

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
eight CPUs online. Boot 26 ran Bash, uname and dmesg successfully and
returned to LK after sending 30 console frames. The original Android boot
partition was restored and verified against the saved SHA-256 digest.

On the Samsung ANA6705, LK reports the start of the reserved framebuffer
at `0x77110000` and leaves two 540-pixel overlays reading the third page
at `0x784fc000` and `0x784fc870`. Each row occupies 4352 bytes. The screen
holds its previous frame until a DSI memory write. The refresh driver
checks the inherited display state and schedules a transfer after VT
updates, using display mutex 0 at `0x14117000`. It leaves LK's panel,
clock rates and compression settings in place. Simplefb holds the clocks
for both pipes, including MDP AAL4 and AAL5. The refresh driver holds the
panel supply, pauses updates during suspend and checks the inherited
state on resume. The display GCE observes DSI0 frame completion, with a
polling fallback. See [the display port notes](display-port.md) for the
DRM handoff plan. Arbitrary mmap updates, modesetting and panel power
cycling remain unsupported.

The fourth boot visibly replaced the OPPO splash. Framebuffer readback
matched eight 80 by 80 Tux logos and showed text beneath them. The check
starts at 2166136261, XORs each opaque ARGB pixel into the accumulator,
then multiplies by 16777619 modulo 2^32. The expected value for each copy
of `drivers/video/logo/logo_linux_clut224.ppm` is `0x642ef53e`. The font is
Terminus 16 by 32. The VT displays kernel messages and the initramfs check
result. Bash input is on USB serial.

## Boot 26 hardware checks

The timed image with the optional sleep test had SHA-256
`8bdc3b0a79066fb90eb2dbc9fe1bcc48f7e539bc88e5bdb7eb4c6903feb38a6e`.
The untimed shell image was verified offline. USB ACM enumerated on the
Arch host. Interactive USB input remains unverified.

* The RTC woke the system from suspend-to-idle after 4712 ms on IRQ 236.
  Both the device sleep test and actual suspend completed before USB
  gadget setup. The display reported 30 GCE completions for 30 console
  frames. Touch and both volume keys produced events on boot 20.
* All eight CPUs entered PSCI power-down. CPUFreq changed the little
  cluster between 895499 and 1790999 kHz and the big cluster between
  364999 and 729999 kHz, then restored schedutil. Both policies use
  dividers at the voltage left by LK. All eight CPU and both GPU sensor
  zones have passive cooling maps. Thermal trip behavior under sustained
  load remains untested.
* Linux disabled unused clocks, power domains and regulators. The timed
  check repeated the GPU jobs, read the gauge and checked the DRAM,
  panel and UFS rails after the delayed regulator cleanup. UFS enumerated
  three logical units, including the 256 GB user unit. This checks device
  registration only. The test does not mount filesystems or write to UFS.
* Panfrost reported product 0x9080 with shader mask 0x660067. The test
  verified runtime suspend, a moving timestamp and WRITE_VALUE jobs at
  both 350 and 675 MHz. Intermediate 492 and 614 MHz operating points
  are configured. The rails stay at 750 mV. Mesa remains untested.
* The MT6885 and MT6359 sound card registered playback and capture.
  Speaker output and microphone capture remain untested.

LK places the kernel at 0x40080000, which produces a nonfatal alignment
warning. Deep sleep, voltage scaling across the full CPU and GPU ranges,
CCI and DRAM scaling, and charger control remain incomplete. The gauge
and USB voltage readings alone cannot establish charging. Use short,
attended tests until the thermal and charging paths have been validated.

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
Use `--require-s2idle` to require the optional RTC wake test.
