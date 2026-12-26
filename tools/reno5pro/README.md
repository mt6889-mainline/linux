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
bash "$T/test.sh" arch-test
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

For an untimed shell, use `bash "$T/test.sh" arch-shell`.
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
TEST_S2IDLE=1 bash "$T/build.sh" arch-test
bash "$T/build.sh" arch-shell
```

The Arch images include a small Arch Linux ARM userspace with Bash,
coreutils, dmesg and mtools. The build checks package hashes and signatures.
Only a RAM filesystem is available. The USB disk labeled `RENO5PRO` holds
64 MiB and contains `UNAME.TXT`. Timed builds export it read-only. In an
untimed shell, eject it on the host before using `transfer list`,
`transfer get NAME` or `transfer put PATH`. Run `transfer attach` to
share the disk again. Copy files off before rebooting.

The `arch-v2-test` target selects the downstream MediaTek DRM stack and
uses a separate build directory. By default it keeps the console visible,
checks the RTC and samples the active CRTC at startup, after regulator
cleanup and after the video power cycles. It also arms a 75-second
emergency restart. A hardware lockup can still require the buttons.
The `arch-test` target retains the earlier LK display path.

Set `TEST_S2IDLE=1` on a timed v2 build to exercise device suspend and
then enter suspend-to-idle with a five-second RTC alarm. Expect two brief
blanks before USB appears and a brightness change a few seconds after USB
connects. Keep any existing RTC alarm intact. If Linux cannot arm the
test alarm, it skips sleep. The standard timed LK target runs the device
suspend test after a successful alarm check. The shell images skip sleep
tests.

Set `TEST_AUDIO=1` to check the MT6359 capture pointer and rail on a timed
boot. The test does not save audio. To build and check the combined test,
use the following commands with the extracted log from that boot.

```bash
TEST_S2IDLE=1 TEST_AUDIO=1 bash "$T/build.sh" arch-v2-test
# After the test, restore Android and extract the new console as described below.
python3 "$T/check-boot.py" --require-kms --require-arch --require-s2idle \
    --require-audio "$snapshot.log"
```

Each build replaces its corresponding image and checksum in `out/`.
The alternative `test` and `shell` targets copy Bash, uname and dmesg from the phone's Termux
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
eight CPUs online. Boot 31 ran Arch Linux ARM Bash, uname and dmesg and
returned to LK after 340 confirmed display transfers. The original Android boot
partition was restored and verified against the saved SHA-256 digest.

On the Samsung ANA6705, LK reports the start of the reserved framebuffer
at `0x77110000` and leaves two 540-pixel overlays reading the third page
at `0x784fc000` and `0x784fc870`. Each row occupies 4352 bytes. The screen
holds its previous frame until a DSI memory write. The default atomic DRM
driver uses display mutex 0 at `0x14117000` to send console damage. It
preserves LK clock rates and compression, holds the panel supply and
checks the scanout after suspend. The display GCE observes DSI0 frame
completion. This path has one fixed mode. See [the display port notes](display-port.md)
for the separate v2 pipeline and refresh switching work.

The fourth boot visibly replaced the OPPO splash. Framebuffer readback
matched eight 80 by 80 Tux logos and showed text beneath them. The check
starts at 2166136261, XORs each opaque ARGB pixel into the accumulator,
then multiplies by 16777619 modulo 2^32. The expected value for each copy
of `drivers/video/logo/logo_linux_clut224.ppm` is `0x642ef53e`. The font is
Terminus 16 by 32. The VT displays kernel messages and the initramfs check
result. Bash input is on USB serial.

## Hardware status on CPH2201

The table records what ran on this handset using Linux 7.4 and a RAM-only
Arch Linux ARM shell. Boot 61 passed 93 checks, including the optional
sleep and audio checks. Boot 62 kept the console visible during the video
power tests and passed 90 checks. Both runs skipped three manual input
checks. Boot 62 also skipped the two sleep checks by design. Neither run
had a failed check. Both ended with a verified restore of the original
Android boot partition. These are short hardware tests. A full Arch
installation and a graphical session remain untested.

Boot 86 passed 108 checks on the combined sensor and radio image. It
skipped the three manual input checks. After 4005 ms in suspend-to-idle,
the RTC woke the phone. All three passive scans received beacons on both
bands. The Bluetooth controller answered during the second scan. The
complete log includes the return to LK. The restored Android boot
partition matched the backup.

| Component | Status | Evidence and limits |
| --- | --- | --- |
| Boot, memory and chip ID | Works | LK starts Linux. All eight CPUs come online. Linux sees 12 GiB of RAM and detects the MT6885 family. Bash, uname and dmesg run from the initramfs. |
| CPU and power | Partial | Both clusters enter PSCI power-down and switch between three divider settings. Little cluster runs at 895, 1343 and 1791 MHz with 800, 812.5 and 931.25 mV. Big cluster runs at 365, 547 and 730 MHz at 650 mV. Values are rounded. |
| Suspend | Partial | Device suspend and an RTC wake from suspend-to-idle after 4091 ms on IRQ 236 passed on boot 61. Deep sleep remains untested. |
| Display | Partial | Downstream DRM v2 drives the 1080 × 2400 console and Linux logos. The ANA6705 panel measured about 60 Hz across resume. Brightness read back as 400 and 640 on boot 61. Boot 62 had no visible blanking. Boot 68 maintained 60 Hz and brightness 1023 across the video power tests. No 90 Hz result yet. |
| Touch and volume keys | Works | Samsung S6SY792 touch and both volume keys delivered events on boot 28. The separate PMIC power key registers and still needs a press test. |
| GPU | Partial | Panfrost G77 completed WRITE_VALUE jobs across runtime suspend. The clock and voltage changed between 350 MHz at 625 mV and 836 MHz at 750 mV. Mesa rendering remains untested. |
| MDP and video power | Works in timed tests | MDP shuts off at idle and wakes on demand. Both decoder and both encoder clock controllers and all four video SMI larbs passed three runtime PM cycles each on boots 61, 62 and 68. The MDP protection timeouts did not recur. |
| Clocks and interconnect | Partial | MM and MDP gates, display CMDQ, SMI, DVFSRC and EMI interconnect drivers bind. Dynamic CCI and DRAM scaling remain incomplete. |
| Hardware video | Pending | No decoded or encoded frame yet. Codec buffers still need IOMMU mappings and VCU integration. |
| UFS | Partial | Three logical units enumerated, including the 256 GB user unit. No filesystem mount or write test. |
| USB | Partial | ACM and a read-only 64 MiB FAT RAM disk enumerate. The host read UNAME.TXT. Host mode and writable transfers remain unverified. |
| Pinctrl, GPIO and I²C | Partial | Active board devices include the touchscreen, volume keys and battery gauge. Other pins and buses are untested. |
| Battery and thermals | Partial | Gauge current, voltage, temperature, MP2650 status and limits, LVTS readings and cooling maps are present. Sustained load and charge control need validation. |
| Audio | Partial | MT6885 and MT6359 register playback and capture. The 48 kHz capture pointer advanced 3104 frames on boot 68 and VAUD18 switched on and off. Microphone signal, headset routing and speaker output remain unverified. |
| Torch and notification light | Unverified | Two MT6360 flash channels registered at brightness zero. Neither has a confirmed light output. A physical notification LED is unconfirmed. |
| Vibration | Failing | The AW8697 ID read timed out. I²C9 is disabled until the actuator responds. |
| Wi-Fi | Partial | Gen4m brings up wlan0 without a firmware reset. On boot 85 the firmware completed all 38 requested channels in each of three passive scans. Association, DHCP and data transfer remain untested. |
| Radio power management | Partial | On boots 85 and 86, the test changed and restored the nl80211 power-save setting on each interface cycle. No AHB RX sleep protection errors appeared. Connected suspend and actual power draw remain untested. |
| Bluetooth | Partial | On boot 86 hci0 returned its version, verified its factory address and reported LE features after an idle interval during a Wi-Fi scan. Pairing, data transfer and Bluetooth audio remain untested. |
| Accelerometer and gyroscope | Works on demand | The LK-staged SCP runs NanoHub. The BMI160 returned changing three-axis readings through IIO. The driver sent factory calibration for acceleration, gyro and light. Continuous streaming remains untested. |
| Compass | Partial | The AKM09918 supplies changing magnetic field samples. The field magnitude needs investigation before using these readings for heading. |
| Ambient light | Partial | The TCS3701 returned raw IIO readings of 712 and 1032 on boot 68. Lux conversion and automatic brightness are unverified. See the [NanoHub guide](../../Documentation/iio/mt6885-nanohub.rst) for units and calibration. |
| Proximity, barometer and GPS | Pending | No Linux proximity reading or GNSS fix yet. Android's sensor list did not expose a barometer. |
| UART and SPI | Untested | No external loopback or peripheral transfer test. |
| Camera, modem and fingerprint | Deferred | No functional test on this kernel. |

On boot 60, bit 19 in both SPM power status registers cleared after
unused clock cleanup and returned when the codec tests started. MDP no
longer needs a permanent power vote. Actual battery savings remain
unmeasured. See [power and performance references](references.md#power-and-performance).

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
For `arch-radios-test`, add `--require-sensors --require-radios --require-wifi-scan`
to check sensor readings, Bluetooth commands, Wi-Fi firmware and station
readiness, radio power transitions and passive reception. The timed test
cycles wlan0 three times and logs aggregate counts for each band. It
does not join a network.
