# MT6889 mainline port

MediaTek MT6889 (Dimensity 1000+) - mainline Linux port for the OPPO
Reno5 Pro 5G (PDSM00 / OPE4A3).

This document records the target hardware, the design decisions, the
boot chain, the memory map, the driver coverage, the build and image
packaging steps, the debugging paths and the remaining work. It is written
for whoever continues the port after me, including future me.

Statements are qualified where it matters:

- **verified** - checked on this unit (live device tree, partition data,
  register values) or by a build;
- **assumed** - plausible from the vendor sources but not confirmed on
  hardware;
- **missing** - no source of truth is available yet.

---

## 1. Status at a glance

| Area | State |
| --- | --- |
| SoC device tree | `mt6889.dtsi`, builds |
| Board device tree | `mt6889-oplus-20131.dts`, builds |
| Recovery device tree | `mt6889-oplus-20131-recovery.dtsi`, builds |
| Embedded-DTB boot mechanism | implemented, builds |
| uniLoader boot path | MT6889 board port and recovery image builder, builds |
| Recovery image | packaged, **not booted successfully yet** |
| Console | UART0 described; USB gadget path not built yet |
| Storage | eMMC controller described; never probed |
| Display | simple-framebuffer only; no KMS driver |
| Power domains | MTCMOS exposed as clocks only |
| Full Linux userspace | not yet |

The complete tree builds both `Image` and `dtbs` with the in-tree Neutron
clang 24 toolchain.

---

## 2. Target hardware

### 2.1 Device

| Item | Value | Source |
| --- | --- | --- |
| Marketing name | OPPO Reno5 Pro 5G | public |
| Model | PDSM00 | live FDT / `getprop` |
| Board | OPE4A3 | live FDT / `getprop` |
| Project codes | 20131, 20255 (variants) | vendor DTS |
| SoC | MT6889Z/CZA | live FDT |
| DRAM | 12 GiB at `0x40000000` | live FDT, `/proc/meminfo` |
| Android kernel | 4.19.325 OPPO tree | `android_kernel_oppo_mt6889` |

### 2.2 SoC

| Item | Value |
| --- | --- |
| Name | MediaTek MT6889 (Dimensity 1000+) |
| CPU | 4x Cortex-A77 + 4x Cortex-A55 |
| GPU | Mali-G77 MC9 |
| Process | MediaTek 5G SoC, integrated modem |
| Platform family | shares MT6885/MT6893 blocks |

The vendor device tree labels the big cores `arm,cortex-a75` and gives a
2.171 GHz maximum. The public MT6889 specification is Cortex-A77; the
port uses A77. The vendor OPP tables are kept as-is.

### 2.3 Power management ICs

| PMIC | Bus | Role |
| --- | --- | --- |
| MT6359 | PWRAP (`0x10026000`) | main PMIC: regulators, RTC, keys, ADC, codec |
| MT6360 | I2C5, address `0x34` | charger, Type-C/TCPC, bucks, LDOs, LEDs, ADC |
| MT6315 #6 | SPMI USID 6 | CPU cluster bucks (`vbuck1`, `vbuck3`, `vbuck4`) |
| MT6315 #7 | SPMI USID 7 | GPU/other bucks (`vbuck1`, `vbuck3`, `vbuck4`) |

The vendor tree maps `mt_pmic_vusb_ldo_reg` to the USB 3.3 V rail,
`mt_pmic_vemc_ldo_reg` to UFS/eMMC, and `mt_pmic_vsram_proc1/proc2_ldo_reg`
to the CPU SRAM rails.

### 2.4 Display, touch and storage

| Block | Value |
| --- | --- |
| Panel | 1080x2400 AMOLED, Samsung ANA6705, OCP2130 gate IC |
| Panel driver name | `oppo20131_samsung_ana6705_1080p_dsi_cmd` |
| Touch | Samsung S6SY792, I2C0 `0x48`, IRQ GPIO21, reset GPIO20 |
| Touch matrix | 16 TX x 36 RX |
| Storage (vendor) | eMMC controller `0x11230000` enabled by overlay; UFS host `0x11270000` also described |
| Boot devices | `soc/11230000.mmc`, `soc/11270000.ufshci` (from bootargs) |

The Reno5 Pro 5G is normally a UFS phone; the vendor overlay nevertheless
enables `mmc0` with HS400 capabilities. Which one is the real root device
has not been confirmed.

---

## 3. Repository layout

All paths are relative to the `mainline-linux` repository root.

### 3.1 Device trees

| File | Contents |
| --- | --- |
| `arch/arm64/boot/dts/mediatek/mt6889.dtsi` | SoC: CPUs, OPP, GIC, timer, PSCI, fixed clocks, clock controllers, pinctrl, UART, APDMA, eMMC, I2C0-9, SPI0, auxadc, PWRAP, SPMI, USB, watchdog, DVFSRC, MCUCFG |
| `arch/arm64/boot/dts/mediatek/mt6889-oplus-20131-common.dtsi` | 12 GiB memory node and every LK firmware carve-out |
| `arch/arm64/boot/dts/mediatek/mt6889-oplus-20131.dts` | Full board: eMMC, MT6360, touch, keys, USB, MT6315, simplefb |
| `arch/arm64/boot/dts/mediatek/mt6889-oplus-20131-recovery.dtsi` | Minimal recovery tree: console, PWRAP/MT6359, watchdog, simplefb |
| `arch/arm64/boot/dts/mediatek/mt6889-oplus-20131-recovery.dts` | Thin wrapper for the recovery DTB |
| `arch/arm64/boot/dts/mediatek/mt6893-pinfunc.h` | MT6893 pin function macros, identical to the vendor MT6885 ones |

### 3.2 Kernel integration

| File | Contents |
| --- | --- |
| `arch/arm64/kernel/mt6889-board.dts` | Board tree linked into `Image` |
| `arch/arm64/kernel/mt6889-dtb.S` | `.incbin` of `mt6889-board.dtb`, exports `_binary_*` symbols |
| `arch/arm64/kernel/setup.c` | Installs the embedded tree in `setup_arch()` |
| `arch/arm64/kernel/Makefile` | `obj-y += mt6889-dtb.o`, `targets += mt6889-board.dtb` |
| `arch/arm64/configs/mt6889_defconfig` | Defconfig derived from the arm64 defconfig |

### 3.3 Carried driver changes

| File | Change |
| --- | --- |
| `drivers/clk/mediatek/*` | MT6893 clock controllers from the MT6891-Mainline project |
| `drivers/pinctrl/mediatek/pinctrl-mt6893.c` | MT6889 compatible, same pin data |
| `drivers/soc/mediatek/mtk-pmic-wrap.c` | MT6889 PWRAP compatible (MT6873 data) |
| `drivers/spmi/spmi-mtk-pmif.c` | MT6889 PMIF compatible and bus lifetime fixes |
| `drivers/cpufreq/mediatek-cpufreq.c` | MT6889 platform data, shared Vproc/Vsram tracking lock |
| `drivers/cpufreq/cpufreq-dt-platdev.c` | Block `cpufreq-dt` from claiming MT6889 |
| `drivers/mfd/mt6360-core.c` | Regulator MFD cell gets an OF node |
| `drivers/input/touchscreen/s6sy761.c` | S6SY792 16-byte event variant |
| `drivers/usb/typec/tcpm/tcpci_mt6360.c` | Alert unmask and vendor CC setup |
| `drivers/i2c/busses/i2c-mt65xx.c` | Recovery/optional-supply fixes |

---

## 4. Why the MT6893 platform is reused

MT6889 is not the same die as MT6893, but MediaTek's own MT6885 device tree
binds most of the hardware through MT6893 compatibles:

```
topckgen:  "mediatek,mt6893-topckgen"
infracfg:  "mediatek,mt6885-infracfg_ao", "mediatek,mt6893-infracfg_ao"
apmixed:   "mediatek,mt6893-apmixedsys"
scpsys:    "mediatek,mt6893-scpsys", "mediatek,mt6885-scpsys"
mmsys:     "mediatek,mt6885-mmsys", "mediatek,mt6893-mmsys"
mdpsys:    "mediatek,mt6885-mdpsys", "mediatek,mt6893-mdpsys"
vdec:      "mediatek,mt6893-vdecsys"
venc:      "mediatek,mt6893-vencsys"
cam:       "mediatek,mt6893-camsys_main"
audio:     "mediatek,mt6893-audiosys"
```

Further evidence collected while comparing the vendor MT6885 tree with
the MT6893 mainline port:

- the vendor MT6885 pin function header is **byte-identical** to the
  mainline MT6893 one (1125 macros);
- the vendor MT6885 APMIXED table has the same 17 PLLs with the same
  names as the MT6893 driver;
- 109 clock IDs are common between the vendor MT6885 clock driver and the
  MT6893 mainline clock drivers;
- the INFRA_AO gate tables have the same gates, in the same order, with
  the same register bits (only the `ifrao_`/`infra_ao_` prefix differs).

So porting the MT6893 clock, pinctrl and PMIC-wrapper drivers gives MT6889
a working platform description, which is exactly what the vendor kernel
does internally.

---

## 5. Boot chain

### 5.1 Overview

```
power on
  -> preloader
  -> LK
  -> GenieZone (EL2)
  -> Linux (EL1)
  -> initramfs / recovery
```

LK loads an Android boot image (mkbootimg header v2), applies the `dtbo`
overlay on top of the base DTB, and jumps to the kernel. GenieZone runs
at EL2 and owns TEE; Linux runs at EL1.

### 5.2 The DTBO rule

LK calls `ufdt_apply_overlay()` with the dtbo partition on top of the base
tree from the boot image. The overlay has a `__fixups__` section naming
about 60 symbols (`mmc_fixed_3v3`, `reserved_memory`, `chosen`, `i2c0..9`,
`gpio`, `touch`, `usb0phy`, `mtkfb`, `dsi0`, `charger`, ...). A minimal
custom DTB does not provide them, and LK then refuses to boot the kernel:

```
ERROR: ufdt_overlay_do_fixups():No node __symbols__ in main dtb.
ERROR: ufdt_overlay_do_fixups():Couldn't find 'mmc_fixed_3v3' ...
ufdt_apply_overlay() failed!
boot image dtb_overlay fail
```

The MT6893 project proved both alternatives fail: a raw custom DTB is
rejected by LK, and a custom DTB wrapped in the DTBO container dies early
in the kernel. The only working shape is:

1. boot image carries the **stock DTB** (and the stock DTBO);
2. the board tree is linked into the kernel `Image`;
3. `setup_arch()` installs it right after `setup_machine_fdt()`.

### 5.3 The embedded-DTB swap

`arch/arm64/kernel/mt6889-dtb.S`:

```asm
	.section .rodata, "a"
	.balign 8
	.global _binary_mt6889_board_dtb_start
	.global _binary_mt6889_board_dtb_end
_binary_mt6889_board_dtb_start:
	.incbin "arch/arm64/kernel/mt6889-board.dtb"
_binary_mt6889_board_dtb_end:
```

`setup_arch()` in `arch/arm64/kernel/setup.c`, right after
`setup_machine_fdt(__fdt_pointer)`:

```c
{
	extern char _binary_mt6889_board_dtb_start[];
	extern char _binary_mt6889_board_dtb_end[];

	pr_info("MT6889-DTB: overriding LK FDT with embedded board tree (%d bytes)\n",
		(int)(_binary_mt6889_board_dtb_end -
		      _binary_mt6889_board_dtb_start));
	early_init_dt_verify(_binary_mt6889_board_dtb_start,
			     __pa(_binary_mt6889_board_dtb_start));
	early_init_dt_scan_chosen(boot_command_line);
}
```

Why this exact point and these calls:

- `setup_machine_fdt()` has already consumed LK's `/memory` and
  `/chosen` into memblock, so the real 12 GiB layout and the ATAG data
  are preserved.
- `early_init_dt_verify()` re-checks the FDT header and recomputes the
  CRC. A bare pointer assignment would leave the early checksum in place
  and `of_fdt_raw_init()` would later refuse to export
  `/sys/firmware/fdt`.
- `early_init_dt_scan_chosen()` re-reads `/chosen/bootargs` from our tree,
  which is how our command line becomes effective.

`mt6889-board.dtb` is built by the normal DTC rules from
`arch/arm64/kernel/mt6889-board.dts`, which includes the recovery tree.

### 5.4 Boot image contract (PDSM00 recovery)

Measured from the stock recovery image:

| Field | Value |
| --- | --- |
| Header version | 2 |
| Page size | 2048 |
| Base | `0x40078000` |
| Kernel | `0x40080000` (offset `0x8000`) |
| Ramdisk | `0x47c80000` (offset `0x07c08000`) |
| Tags | `0x4bc80000` (offset `0x0bc08000`) |
| DTB | `0x4bc80000` (offset `0x0bc08000`) |
| cmdline | `bootopt=64S3,32N2,64N2,androidboot.selinux=permissive buildvariant=eng` |

`bootopt` must be preserved: LK uses it for CPU bring-up.

### 5.5 Two silent killers

1. **`text_offset`**. The arm64 `Image` header at offset 8 must contain
   `0x80000`. The build produces `0`. LK may compute the entry point from
   it.
2. **gzip header**. LK's gunzip cannot handle the optional FNAME field.
   The stream must have `FLG = 0`, `MTIME = 0` and `OS = 10`:

   ```
   1f 8b 08 00 00 00 00 00 02 0a
   ```

Both are applied when preparing `recovery-mt6889.img`.

### 5.6 DTB container

The stock DTB section is not a raw FDT. It is a big-endian 64-byte header
followed by the FDT:

```
magic 0xd7b7ab1e
total size (header + FDT)
0x20 0x20 0x1 0x20 0x800 0x0
FDT size
header size 0x40
6 x 0
```

Verified byte-for-byte against the stock image. Our own tree no longer
needs this wrapper because it is embedded in the kernel, but the stock
DTB in the boot image keeps its original wrapper.

### 5.7 Slots and write protection

From the MT6893 documentation, confirmed on sibling devices:

- these phones use A/B slots (`slot_suffix=_a`), LK exposes
  `slot-successful`, `slot-unbootable` and `set_active`;
- LK write-protects boot partitions before starting Linux (`Part_WP`);
  writing them from Android with `dd` silently fails, only fastboot/LK
  writes are real.

For experiments, prefer the recovery partition (this port) or the inactive
slot, and keep the stock recovery image.

### 5.8 uniLoader boot path

uniLoader is a minimal bootloader that can replace the "kernel" payload of
the boot image: LK loads and decompresses it, and uniLoader boots the real
Linux Image with its own embedded DTB, ignoring the tree LK passed in x0.
This sidesteps the DTBO fixup problem of section 5.2 entirely.

The `../uniloader` repository carries the MT6889 port (`MT6889` SoC,
`OPPO_20131` board: MTK UART0 early console, watchdog disable, simplefb)
and `scripts/oppo-20131-recovery.sh`, which embeds the kernel Image, the
board DTB and the initramfs, builds uniLoader and repacks the stock
recovery geometry (base 0x40078000, 2048-byte pages, header v2):

```sh
KERNEL_IMAGE=.../arch/arm64/boot/Image \
KERNEL_DTB=.../mt6889-oplus-20131.dtb \
RAMDISK=.../initramfs.cpio.gz \
../uniloader/scripts/oppo-20131-recovery.sh out/recovery-uniloader.img
```

The stock recovery DTB and recovery DTBO stay in the image so LK's overlay
still applies before it jumps to uniLoader.  The script also normalises the
gzip header for LK (FLG 0, MTIME 0, OS 10, see section 5.5).

---

## 6. Memory map

### 6.1 DRAM

```
memory@40000000 {
	device_type = "memory";
	reg = <0 0x40000000 0x3 0x00000000>;  /* 12 GiB */
};
```

Verified from the live LK device tree and `/proc/meminfo`.

### 6.2 Firmware carve-outs

All fixed regions from the LK device tree of this unit, reserved
`no-map`. Dynamic alloc-range regions (ION, consys, WiFi, GPS, SCP share,
SSPM share, ADSP share, MCUPM share, SMMR CMA) are not included: they are
runtime allocations with no fixed address in the live tree.

| Region | reg |
| --- | --- |
| `dramc-rk0@13ffff000` | `<0x1 0x3ffff000 0 0x1000>` |
| `dramc-rk1@33ffff000` | `<0x3 0x3ffff000 0 0x1000>` |
| `emi-mbist@7ffff000` | `<0 0x7ffff000 0 0x1000>` |
| `gz@7ea00000` | `<0 0x7ea00000 0 0x1400000>` |
| `gz-log@7e800000` | `<0 0x7e800000 0 0x41000>` |
| `log-store@7ffbf000` | `<0 0x7ffbf000 0 0x40000>` |
| `atf@4ce00000` | `<0 0x4ce00000 0 0x200000>` |
| `atf-ramdump@bff80000` | `<0 0xbff80000 0 0x80000>` |
| `atf-log@bfe00000` | `<0 0xbfe00000 0 0x40000>` |
| `tee-secmem@7e400000` | `<0 0x7e400000 0 0x400000>` |
| `sspm@7feb0000` | `<0 0x7feb0000 0 0x100000>` |
| `tee@78f00000` | `<0 0x78f00000 0 0x5500000>` |
| `mcupm@7e900000` | `<0 0x7e900000 0 0x100000>` |
| `picachu@ffe00000` | `<0 0xffe00000 0 0x80000>` |
| `aee-kinfo@4d000000` | `<0 0x4d000000 0 0x10000>` |
| `ramoops@4d010000` | `<0 0x4d010000 0 0xe0000>` |
| `minirdump@4d0f0000` | `<0 0x4d0f0000 0 0x10000>` |
| `framebuffer@77110000` | `<0 0x77110000 0 0x1df0000>` |
| `vpu-binary@bd6c0000` | `<0 0xbd6c0000 0 0x2740000>` |
| `spm@75700000` | `<0 0x75700000 0 0x10000>` |
| `scp@9fa00000` | `<0 0x9fa00000 0 0x500000>` |
| `ccci-tag@bff70000` | `<0 0xbff70000 0 0x10000>` |
| `md-mem@de000000` | `<0 0xde000000 0 0x2360000>` |
| `md-mem@e1000000` | `<0 0xe1000000 0 0x150000>` |
| `md-mem@e2000000` | `<0 0xe2000000 0 0x7050000>` |
| `md-mem@f81d0000` | `<0 0xf81d0000 0 0x3e30000>` |
| `ap-md-nc-smem@8e000000` | `<0 0x8e000000 0 0x1800000>` |
| `ap-md-c-smem@88000000` | `<0 0x88000000 0 0x4960000>` |
| `adsp@74000000` | `<0 0x74000000 0 0xe30000>` |
| `dpm@ffc70000` | `<0 0xffc70000 0 0x190000>` |

Notable:

- The framebuffer ends exactly at `0x78f00000`, the start of the TEE
  region. That adjacency is what identifies `0x77110000` as the real
  scanout buffer; the `chosen` node still carries a stale
  `atag,videolfb-fb_base_l = 0x7e020000`, which would overlap the GZ
  region and cannot be right.
- `ramoops@4d010000` doubles as the pstore backend.
- The two `dramc-rk` regions sit at the 4 GiB boundaries inside the 12 GiB
  window, confirming the DRAM size.

### 6.3 LK-injected data

At boot LK rewrites `/memory` (`reg` to the real size) and adds
`mblock_info`, `orig_dram_info`, `tee_reserved_mem`, and dozens of ATAG
properties under `/chosen` (`linux,initrd-start/end`, `atag,videolfb*`,
`atag,mdinfo`, `ram_console`, `log_store`, ...). Our DTB only needs the
`/memory` and `/chosen` anchors; LK fills the rest before the swap.

---

## 7. Clocks and power

### 7.1 Clock controllers

| Node | Address | Driver |
| --- | --- | --- |
| `topckgen` | `0x10000000` | `clk-mt6893-topckgen.c` |
| `infracfg_ao` | `0x10001000` | `clk-mt6893-infra_ao.c` |
| `apmixedsys` | `0x1000c000` | `clk-mt6893-apmixedsys.c` |
| `mcusys` | `0x0c53a000` | `clk-mt6893-mcucfg.c` |
| `imp_iic_wrap_c` | `0x11008000` | `clk-mt6893-imp_iic_wrap.c` |
| `imp_iic_wrap_e` | `0x11cb2000` | `clk-mt6893-imp_iic_wrap.c` |
| `imp_iic_wrap_s` | `0x11d05000` | `clk-mt6893-imp_iic_wrap.c` |
| `imp_iic_wrap_n` | `0x11f02000` | `clk-mt6893-imp_iic_wrap.c` |
| `scpsys` (MTCMOS clocks) | `0x10001000`, `0x10006000`, `0x10000000` | `clk-mt6893-pg.c` |

Fixed oscillators in the SoC tree: `clk26m` (26 MHz), `clk13m`
(13 MHz), `clk32k` (32 kHz), `ulposc` (260 MHz). The architected timer uses
13 MHz directly, matching the vendor DTS.

### 7.2 CPU DVFS

- CPU nodes carry `clocks = <&mcusys 0|1>, <&clk26m>` and
  `clock-names = "cpu", "intermediate"`.
- `mediatek-cpufreq` has MT6889 platform data (`min_volt_shift 100000`,
  `max_volt_shift 250000`, `proc_max_volt 1050000`, `sram_min_volt
  850000`, `sram_max_volt 1118750`, `ccifreq_supported`).
- `Vproc`/`Vsram` supplies are **not** wired to the CPU nodes. The vendor
  tree puts them on its DVFS processor node (`proc1 = MT6315 6 vbuck1`,
  `proc2 = MT6315 6 vbuck3`), and the buck-to-cluster mapping has not been
  confirmed. Without supplies cpufreq can still scale the clock.

### 7.3 DVFSRC

```
dvfsrc: dvfsrc@10012000 {
	compatible = "mediatek,mt6893-dvfsrc";
	reg = <0 0x10012000 0 0x1000>, <0 0x10006000 0 0x1000>;
	interrupts = <GIC_SPI 249 IRQ_TYPE_LEVEL_HIGH>;
};
```

The MT6893 DVFSRC and regulator data are already upstream.

### 7.4 MTCMOS

There is no `power-controller` in the tree because no available source
contains the domain parent topology: not the vendor DTS, not the live
FDT, not the MT6893 reference tree, not the upstream patch series (it only
added driver data).

Following the MT6893 project, MTCMOS islands are exposed as clocks
instead:

- `clk-mt6893-pg.c` models the MFG islands for real;
- the remaining indices are no-op placeholders so `clk_get()` and
  `prepare_enable()` do not fail;
- the display and GPU rely on the power state the bootloader left.

This is enough to boot, not enough for suspend or for powering a domain
that is off.

### 7.5 PMIC regulators

- **MT6359** (PWRAP): full regulator set from `mt6359.dtsi`; the board
  uses `vusb` for USB 3.3 V, `vsram_proc1/proc2` for CPU SRAM, `vemc`/
  `vufs` for storage.
- **MT6360** (I2C5): `buck1` (VMDLA), `buck2` (VDRAM1), `ldo6` (VMDDR),
  `ldo7` (VDRAM2), `ldo2` (VTP, touch). The regulator MFD cell had no OF
  node upstream; a one-line MFD fix gives it one so its named IRQs
  resolve.
- **MT6315** (SPMI): USID 6 and 7 with `vbuck1`, `vbuck3`, `vbuck4`.

---

## 8. Peripheral support

### 8.1 Address map

| Node | Address | Compatible | Status |
| --- | --- | --- | --- |
| GIC | `0x0c000000` | `arm,gic-v3` | always |
| topckgen | `0x10000000` | `mediatek,mt6893-topckgen` | always |
| infracfg_ao | `0x10001000` | `mediatek,mt6893-infracfg-ao` | always |
| scpsys clocks | `0x10001000`+ | `mediatek,mt6893-scpsys-clk` | always |
| pinctrl | `0x10005000` | `mediatek,mt6889-pinctrl` | always |
| watchdog | `0x10007000` | `mediatek,mt6589-wdt` | always |
| apmixedsys | `0x1000c000` | `mediatek,mt6893-apmixedsys` | always |
| DVFSRC | `0x10012000` | `mediatek,mt6893-dvfsrc` | always |
| PWRAP | `0x10026000` | `mediatek,mt6889-pwrap` | enabled |
| SPMI | `0x10027000` | `mediatek,mt6889-spmi` | enabled |
| MCUCFG | `0x0c53a000` | `mediatek,mt6893-mcucfg` | always |
| UART0 | `0x11002000` | `mediatek,mt6577-uart` | enabled |
| APDMA | `0x11000a80` | `mediatek,mt6577-uart-dma` | always |
| eMMC0 | `0x11230000` / `0x11f50000` | `mediatek,mt6779-mmc` | enabled |
| eMMC1 | `0x11240000` / `0x11e10000` | `mediatek,mt6779-mmc` | disabled |
| I2C0-9 | see below | `mediatek,mt6893-i2c` | disabled except 0, 5 |
| SPI0 | `0x1100a000` | `mediatek,mt6893-spi` | disabled |
| AUXADC | `0x11001000` | `mediatek,mt6765-auxadc` | disabled |
| USB | `0x11201000`, IPPC `0x11203e00` | `mediatek,mtu3` | enabled |
| T-PHY | `0x11e40000` | `mediatek,mt6893-tphy` | enabled |

I2C bases: 0 `0x11015000`, 1 `0x11d00000`, 2 `0x11d01000`,
3 `0x11cb0000`, 4 `0x11d02000`, 5 `0x11f00000`, 6 `0x11f01000`,
7 `0x11d03000`, 8 `0x11d04000`, 9 `0x11cb1000`.

Interrupts: GIC SPI 109 UART0, 99/103 eMMC0/1, 112-121 I2C0-9,
159 SPI0, 64 auxadc, 96 USB, 212 pinctrl EINT, 220 PWRAP, 221 SPMI,
222 PMIC EINT, 249 DVFSRC, 433 watchdog, 146-149 APDMA.

### 8.2 Storage

- eMMC (`mmc0`): 8-bit, non-removable, HS400 with `hs400-ds-delay =
  0x12814`, `mmc-ddr-1_8v`, `mmc-hs200-1_8v`, `mmc-hs400-1_8v`,
  `supports-cqe`, and the two pin states from the live FDT.
- `max-frequency = <5000000>` follows the vendor tree. That value is
  suspicious for an HS400 part and probably a bring-up leftover; raise it
  only with hardware testing.
- UFS (`0x11270000`) is not described. The vendor folds PHY control into
  the host node, so there is no PHY node or address to describe.

### 8.3 USB

- MTU3 controller, peripheral mode (`dr_mode = "peripheral"`), so the
  board can act as a gadget without a Type-C role switch driver.
- T-PHY at `0x11e40000`: USB2 port at offset 0, USB3 port at `0x700`,
  with the eye tuning values read from the live device tree.
- `vusb33-supply` comes from MT6359 in the board file.
- The xHCI host child is not described yet.

### 8.4 Touch

The Samsung S6SY792 is the same controller family as the upstream
S6SY761, not the same part:

| | S6SY761 (upstream) | S6SY792 (OPPO vendor) |
| --- | --- | --- |
| Event size | 8 bytes | 16 bytes |
| Coordinates | packed 12-bit in bytes 1-3 | full 16-bit, bytes 1-2 / 3-4 |
| Major/minor | bytes 4, 5 | byte 5 |
| Pressure | byte 6 bits 5:0 | byte 7 bits 5:0 |
| Left events | byte 7 bits 5:0 | byte 8 bits 5:0 |

Command set is shared: `0x10` sense on, `0x11` sense off, `0x60/0x61/0x62`
event reads, `0x55` boot status, `0xe4` application mode. The public
S6SY79x discussion confirms device ID `0x3792` and one `s6sy79x.bin`
firmware for the line.

The driver variant in `s6sy761.c` selects event size, left-event offset
and coordinate layout from the OF match data, and supports an optional
reset GPIO. It is build-tested, not hardware-tested. The vendor driver is
3900 lines and additionally handles firmware update, gestures, grip,
self-test and panel specifics; none of that is ported.

### 8.5 Other peripherals

- **UART0**: 8250 MTK, baud from `clk26m`, bus gate
  `CLK_INFRA_AO_UART0`, DMA through APDMA.
- **I2C**: MT65xx driver, 10 buses described. Only I2C0 (touch) and
  I2C5 (MT6360) are enabled.
- **SPI0**: MT6893 SPI compatible, no devices.
- **AUXADC**: MT6765 data, left disabled until a consumer exists.
- **Watchdog**: MT6589 compatible, enabled in recovery. Note it can
  reset a kernel that never opens the device if the bootloader left it
  running.
- **chipid**: `chipid@8000000` with the new `mediatek,mt6889-chipid`
  driver, which registers the hardware code/subcode/version and software
  version on the SoC bus.
- **SPM power domains**: `syscon@10006000` carries a
  `mediatek,mt6893-power-controller` child using the upstream MT6893
  domain data.  The domain hierarchy follows the MTCMOS gate parents of
  the vendor clock driver; the controller is disabled until a board
  enables it.
- **SMI/IOMMU**: `smi@1411f000`, nine larbs and `iommu@1411a000` reuse the
  MT6893 driver data.  The display clock gates have no mainline clock
  provider yet, so clk26m stands in for them (as in MT6891-Mainline) and
  the subtree is disabled until a display or camera driver needs it.

---

## 9. Display

### 9.1 What exists

`simple-framebuffer` at `0x77110000`, 1080x2400, stride 4320, format
`x8r8g8b8`, handled by `simple-drm` (`CONFIG_DRM_SIMPLEDRM`). The
bootloader keeps the DSI panel scanning out of this buffer, so Linux can
take it over without touching the display controller.

These values are **assumed**: only the base and size are verified (from
the LK carve-out). A wrong stride or format garbles the picture, it does
not crash.

### 9.2 What is missing

No KMS driver. The MT6893 project imported MediaTek's vendor DRM stack
(`mediatek_v2`, MML, panel drivers, ~193k lines). For a full Linux desktop
the alternatives are:

1. import the vendor DRM stack and the ANA6705 panel driver from the OPPO
   tree - large, Android-shaped, but known to work on MT6893;
2. add MT6889 MMSYS/MUTEX/DSI data to mainline `mtk-drm` - smaller and
   upstreamable, but needs register knowledge from the vendor driver.

The panel is a Samsung ANA6705 AMOLED with an OCP2130 gate IC, driven in
DSI command mode.

---

## 10. Building

Toolchain: the NDK clang 17 cannot build Linux 7.3 (asm goto in
`kernel/futex/core.c`, `net/core/scm.c`). The in-tree Neutron clang 24
works.

```sh
export PATH=/mnt/project-mainline/toolchains/neutron-clang/bin:$PATH
make O=/tmp/opencode/build-verify ARCH=arm64 LLVM=1 mt6889_defconfig
make O=/tmp/opencode/build-verify ARCH=arm64 LLVM=1 -j8 Image dtbs
```

Artifacts:

- `arch/arm64/boot/Image`
- `arch/arm64/boot/dts/mediatek/mt6889-oplus-20131.dtb`
- `arch/arm64/boot/dts/mediatek/mt6889-oplus-20131-recovery.dtb`
- `arch/arm64/kernel/mt6889-board.dtb` (embedded into Image)

The defconfig enables the MT6893 clock and pinctrl drivers, MTK PMIC
wrap, MT6315, MT6360 charger/TCPC/regulator, MTU3, T-PHY, S6SY761 touch,
MTK IOMMU/SMI/interconnect, DVFSRC, simpledrm, pstore/ramoops and the
MTCMOS clock provider.

---

## 11. Packaging the recovery image

`recovery.img` is the stock OPPO recovery (64 MiB). AIK-Linux unpacks and
repacks it. The recipe used for `recovery-mt6889.img`:

1. unpack the stock image;
2. keep `recovery.img-dtb` and `recovery.img-recovery_dtbo` byte-for-byte;
3. build the kernel, set `text_offset = 0x80000` at byte 8 of the Image
   header;
4. `gzip -9 -n`, then force `FLG = 0`, `MTIME = 0`, `OS = 10` in the gzip
   header;
5. use `recovery.img-kernel` = that gzip, cmdline =
   `console=tty0 console=ttyS0,921600n8
   earlycon=mtk8250,mmio32,0x11002000 bootopt=64S3,32N2,64N2
   androidboot.selinux=permissive buildvariant=eng`;
6. repack and check it is no larger than the 64 MiB stock image.

Verification performed:

- decompressed kernel payload SHA-256 equals the built `Image-fixed`;
- stock DTB and DTBO SHA-256 equal the originals;
- the embedded FDT inside `Image` decompiles to `model = "OPPO PDSM00
  recovery"`.

Output: `/mnt/project-mainline/recovery-mt6889.img` (56.8 MB). The AVB
footer is re-signed with AIK's test key, which only works with an
unlocked bootloader.

---

## 12. Debugging playbook

### 12.1 First, do not lose the phone

The recovery partition is experimental; Android and userdata are
untouched.

If it boot loops:

1. hold Power (or Power + Volume Up) ~20 s to force power off;
2. power on normally - Android should boot;
3. if it goes back to recovery, enter fastboot (Power + Volume Down with
   USB, or `adb reboot bootloader`) and restore the stock recovery:

   ```sh
   fastboot flash recovery /mnt/project-mainline/recovery.img
   fastboot reboot
   ```

Stock recovery SHA-256:
`cd35ddc1a3d5cc8ace210e52385480c021d03f23caa586b491eaf93c75bdeb94`.

If fastboot is unreachable, the MTK BROM path (mtkclient / SP Flash
Tool) is the fallback; it can brick things if the wrong partition is
written.

### 12.2 Reading the failure

| Source | What it tells |
| --- | --- |
| pstore `/sys/fs/pstore` after booting Android | kernel panic/oops from the failed boot |
| expdb partition | LK and GenieZone logs |
| UART0 earlycon | only if the UART is usable on PDSM00 |
| USB gadget `ttyGS0` | the console path the MT6893 project uses |
| Screen | bootloader/recovery UI |

pstore is backed by `ramoops@4d010000`. If it is empty after a failed
attempt, the kernel never reached ramoops init: suspect LK, the boot
image contract, or an early hang.

The vendor kernel command line sets `mtk_printk_ctrl.disable_uart=1`, and
the MT6893 documentation says its device has no usable serial console.
Treat UART output as unconfirmed on PDSM00; USB gadget is the reliable
console.

### 12.3 Useful boot parameters

```
console=tty0 console=ttyS0,921600n8
earlycon=mtk8250,mmio32,0x11002000
clk_ignore_unused regulator_ignore_unused pd_ignore_unused
ignore_loglevel panic=0 printk.devkmsg=on
```

`clk_ignore_unused`, `regulator_ignore_unused` and `pd_ignore_unused`
keep the unused-clock/regulator/power-domain cleanup from turning off
hardware the bootloader set up - important while the power topology is
unknown.

---

## 13. Notes from the stock 4.19 tree

- `mt6885.dts` is the SoC + platform base (8647 lines); board files are
  `/plugin/` overlays applied on top.
- The live root node reports `model = "MT6889Z/CZA"` and
  `compatible = "mediatek,MT6885"`.
- The vendor clock driver is already mainline-shaped
  (`mtk_clk_register_plls`, `mtk_clk_register_gates`,
  `mtk_clk_register_muxes`, `mtk_clk_register_composites`) and its OF match
  table is literally named `of_match_clk_mt6893`.
- The vendor `pinctrl-mt6885.c` uses the mainline `pinctrl-paris.h`
  framework, so the pin data ports over directly.
- The vendor PWRAP uses `mt6885-pwrap`; its register map matches MT6873.
- The CPU OPP tables are conservative (max 2.0 GHz little / 2.2 GHz big)
  and may not reflect MT6889's full bins.

---

## 14. Known gaps and roadmap

### 14.1 Blocking a useful Linux system

1. **Boot test**: flash `recovery-mt6889.img`, collect pstore.
2. **Power domain topology**: dump `pm_genpd_summary` from the running
   vendor kernel, then add the `power-controller` tree. Needed for
   suspend and for any domain the bootloader left off.
3. **Display KMS**: vendor stack import or mainline MMSYS port (see
   section 9).
4. **USB gadget console initramfs**: the MT6891-Mainline recovery
   initramfs gives a `ttyGS0` shell; its Alpine assets are not in the
   repositories.

### 14.2 Later

5. CPU supplies (`Vproc`/`Vsram`) and CCI devfreq.
6. UFS host + PHY.
7. GPU (Mali-G77, panfrost/panthor).
8. WiFi/BT (`connac2`/conninfra).
9. Audio (MT6359 codec + amplifiers).
10. Camera (ISP + sensor drivers).
11. Modem (not mainline).

---

## 15. References

- MT6891-Mainline kernel: <https://github.com/MT6891-Mainline/linux>
- MT6891-Mainline support (stock DTB, docs, patches):
  <https://github.com/MT6891-Mainline/support>
- MT6891-Mainline initramfs: <https://github.com/MT6891-Mainline/initramfs>
- MT6891-Mainline documentation: <https://github.com/MT6891-Mainline/docs>
- Published kernel: <https://github.com/mt6889-mainline/linux>
- OPPO MT6889 vendor kernel: `android_kernel_oppo_mt6889`
- S6SY79x over SPI discussion:
  <https://github.com/derekross/linux-omamobile/pull/8>
- MediaTek Dimensity 1000+ specifications: public product pages
