.. SPDX-License-Identifier: GPL-2.0-only

==============================================
MediaTek MT6889 (Dimensity 1000+) mainline port
==============================================

This document describes the mainline Linux port for the OPPO MT6889
boards (project 20131, marketed as the Reno5 Pro 5G, model PDSM00 /
OPE4A3) and the design decisions behind it.

The port is a working tree, not an upstream submission: it carries a
small amount of local tooling and some unvalidated hardware description.
Statements marked *verified* were checked on this unit or in a build;
statements marked *assumed* still need hardware confirmation.


Target device
=============

.. list-table::
   :widths: 20 80

   * - SoC
     - MediaTek MT6889Z/CZA, Dimensity 1000+: 4x Cortex-A77 +
       4x Cortex-A55, Mali-G77 MC9
   * - Device
     - OPPO Reno5 Pro 5G, PDSM00, board OPE4A3, project 20131
   * - DRAM
     - 12 GiB at physical address 0x40000000 (verified from the live
       FDT)
   * - PMICs
     - MT6359 (PWRAP), MT6360 (I2C5, charger/Type-C/rails),
       MT6315 x2 (SPMI, CPU/GPU bucks)
   * - Storage
     - eMMC controller at 0x11230000 enabled by the vendor overlay;
       a UFS host also exists at 0x11270000 in the base tree
   * - Display
     - 1080x2400 AMOLED, Samsung ANA6705 panel, OCP2130 gate IC
   * - Touch
     - Samsung S6SY792 on I2C0 at 0x48, IRQ GPIO21, reset GPIO20

The vendor tree labels the big cluster ``arm,cortex-a75``; the public
MT6889 specification is Cortex-A77.  The device tree uses A77.


Port status
===========

.. list-table::
   :widths: 25 15 60
   :header-rows: 1

   * - Block
     - Status
     - Notes
   * - Console (UART0)
     - DTS only
     - Address, IRQ and clocks from the vendor tree; see `Debugging`_
   * - Framebuffer console
     - DTS only
     - ``simple-framebuffer`` on the bootloader buffer at 0x77110000
   * - eMMC
     - DTS only
     - HS400 properties and pin states from the live FDT
   * - I2C0-I2C9
     - DTS
     - Controller nodes; only I2C0 (touch) and I2C5 (MT6360) have devices
   * - SPI0
     - DTS
     - Controller node only
   * - MT6359 PMIC
     - DTS
     - Regulators, RTC, keys and power key through PWRAP
   * - MT6315 buck regulators
     - DTS
     - Two SPMI PMICs, USID 6 and 7
   * - MT6360
     - DTS
     - Charger, Type-C TCPC, LDO2 and the always-on bucks/LDOs
   * - USB peripheral
     - DTS
     - MTU3 controller + T-PHY, peripheral mode
   * - CPU DVFS
     - Partial
     - MCUCFG clocks and cpufreq platform data; Vproc/Vsram supplies
       are not wired yet
   * - DVFSRC
     - DTS
     - MT6893 data already upstream
   * - MTCMOS
     - Partial
     - Exposed as clocks, MFG modelled; no power-domain topology
   * - KMS display
     - Missing
     - Needs the vendor DRM stack or a mainline MMSYS port
   * - GPU, WiFi/BT, audio, camera, modem, UFS
     - Missing
     - Vendor-only drivers

Everything above compiles into ``Image`` and the board DTBs; nothing has
been run on hardware yet.


Source layout
=============

Board and SoC description (``arch/arm64/boot/dts/mediatek``):

``mt6889.dtsi``
    SoC description: CPUs, GIC, timer, clocks, pinctrl, UART, eMMC,
    I2C, SPI, auxadc, PWRAP, SPMI, USB, watchdog, DVFSRC.

``mt6889-oplus-20131-common.dtsi``
    Memory map and firmware carve-outs shared by the board and recovery.

``mt6889-oplus-20131.dts``
    Full board: eMMC, MT6360, touch, keys, USB, MT6315.

``mt6889-oplus-20131-recovery.dtsi``
    Minimal tree used by the recovery image and linked into the kernel.

``mt6889-oplus-20131-recovery.dts``
    Standalone recovery DTB.

Kernel integration:

``arch/arm64/kernel/mt6889-board.dts``
    Board tree linked into the Image.

``arch/arm64/kernel/mt6889-dtb.S``
    ``.incbin`` of ``mt6889-board.dtb`` and the ``_binary_*`` symbols.

``arch/arm64/kernel/setup.c``
    Installs the embedded tree in ``setup_arch()``.

``arch/arm64/configs/mt6889_defconfig``
    Defconfig built on the arm64 defconfig.


Boot chain
==========

The boot chain is preloader -> LK -> GenieZone -> Linux.  LK loads an
Android boot image (mkbootimg header v2), applies the ``dtbo`` partition
on top of the base DTB carried in the boot image, and jumps to the
kernel.  GenieZone runs at EL2, Linux at EL1.

Because LK performs ``ufdt_apply_overlay()`` against that base tree, the
boot image **must carry the stock MediaTek DTB**.  A minimally sized
custom DTB has none of the overlay's symbols and LK refuses to boot the
kernel.  The port therefore follows the MT6893 project:

1. the boot image keeps the stock DTB (and the stock DTBO);
2. the board tree is linked into the kernel image;
3. ``setup_arch()`` installs it immediately after
   ``setup_machine_fdt()``, which has already consumed LK's ``/chosen``
   and ``/memory`` into memblock;
4. ``early_init_dt_verify()`` is used instead of a plain pointer
   assignment so the FDT checksum is recomputed for
   ``/sys/firmware/fdt``.

Boot image contract for this unit (from the stock recovery image):

.. list-table::
   :widths: 30 25 45
   :header-rows: 1

   * - Field
     - Value
     - Note
   * - header version / page
     - 2 / 2048
     -
   * - base
     - 0x40078000
     -
   * - kernel
     - 0x40080000
     - gzip, ``text_offset`` in the arm64 header must be 0x80000
   * - ramdisk
     - 0x47c80000
     -
   * - tags
     - 0x4bc80000
     -
   * - dtb
     - 0x4bc80000
     - 64-byte container header + FDT
   * - cmdline
     - ``bootopt=64S3,32N2,64N2 ...``
     - ``bootopt`` is consumed by LK

Two details that silently break the boot:

* the arm64 ``Image`` header at offset 8 must say ``text_offset =
  0x80000``; the build produces 0 and LK may compute the entry from it.
* the gzip stream must have ``FLG = 0`` (no FNAME), ``MTIME = 0`` and
  ``OS = 10``; LK's gunzip cannot handle the optional filename field.

The stock DTB section is not a raw FDT.  It is a big-endian 64-byte
header followed by the FDT:

.. code-block:: text

   magic 0xd7b7ab1e, total size, 0x20, 0x20, 1, 0x20, 0x800, 0,
   fdt size, 0x40, 0, 0, 0, 0, 0, 0


Memory map
==========

DRAM starts at 0x40000000 with 12 GiB.  Every fixed region below is owned
by firmware or the bootloader and is reserved ``no-map`` in
``mt6889-oplus-20131-common.dtsi``.  The complete list came from the LK
device tree of this unit; the significant ones:

.. list-table::
   :widths: 30 25 10 35
   :header-rows: 1

   * - Region
     - Address
     - Size
     - Owner
   * - ATF
     - 0x4ce00000
     - 2 MiB
     - ARM trusted firmware
   * - ATF log / ramdump
     - 0xbfe00000
     - 0x40000 / 0x80000
     - ATF
   * - TEE secure memory
     - 0x7e400000
     - 4 MiB
     - TEE
   * - TEE
     - 0x78f00000
     - 85 MiB
     - TEE / GenieZone
   * - GZ
     - 0x7ea00000
     - 20 MiB
     - GenieZone
   * - SCP
     - 0x9fa00000
     - 5 MiB
     - SCP
   * - SSPM
     - 0x7feb0000
     - 1 MiB
     - SSPM
   * - MCUPM
     - 0x7e900000
     - 1 MiB
     - MCUPM
   * - ADSP
     - 0x74000000
     - ~14 MiB
     - ADSP
   * - Modem shared memory
     - 0x88000000, 0x8e000000
     - 73 MiB, 24 MiB
     - Modem
   * - Modem regions
     - 0xde000000, 0xe1000000, 0xe2000000, 0xf81d0000
     - -
     - Modem
   * - Framebuffer
     - 0x77110000
     - 0x1df0000
     - Bootloader display

The framebuffer ends exactly at 0x78f00000, the start of the TEE region,
which identifies it as the real scanout buffer.

The ``ramoops`` node is at 0x4d010000, 0xe0000, with ``record-size =
0x20000``, ``console-size = 0x40000`` and ``pmsg-size = 0x10000``.


Clocks and power
================

MT6889 belongs to the MT6885/MT6893 platform family.  The vendor MT6885
device tree already binds topckgen, apmixedsys, infracfg_ao, pinctrl and
most syscons through ``mt6893`` compatibles, and the vendor MT6885 clock
tables match the MT6893 data now imported from the MT6891-Mainline
project:

* 17 APMIXED PLLs, identical names and layout;
* identical topckgen mux and divider tables (109 common clock IDs);
* identical INFRA_AO gate tables (same bits, same order, different
  prefix).

Clock controllers described in ``mt6889.dtsi``: topckgen, infracfg_ao,
apmixedsys, MCUCFG, imp_iic_wrap C/E/N/S.

Power:

* ``mcusys`` (MCUCFG at 0xc53a000) drives the CPU clocks and the
  ``mediatek-cpufreq`` driver.
* DVFSRC at 0x10012000 uses the upstream MT6893 data.
* MTCMOS islands are exposed as clocks, following the MT6893 project.
  MFG is modelled; the other indices are no-ops that rely on the power
  state the bootloader left behind.  There is no ``power-controller``
  node because no available source contains the domain parent topology.
* The MT6359 provides regulators, RTC and keys; the MT6315 bucks on SPMI
  power the CPU clusters and GPU; the MT6360 provides charger, Type-C and
  several always-on rails.

CPU supplies (Vproc/Vsram) are deliberately not wired yet: the vendor
tree describes them on its DVFS processor node, not on the CPU nodes, and
the buck-to-cluster mapping has not been confirmed.


Debugging
=========

UART
    ``UART0`` is at 0x11002000, IRQ 109.  The vendor kernel command line
    contains ``mtk_printk_ctrl.disable_uart=1`` and the MT6893 project
    documents that its device has no usable serial console.  Treat UART
    output as unconfirmed on this unit.

USB gadget console
    On MT6893 the only console is the USB gadget serial port
    (``/dev/ttyGS0``), set up by the project's recovery initramfs.  The
    kernel here has MTU3, configfs and FunctionFS enabled.

pstore/ramoops
    A panic from an experimental kernel is written to 0x4d010000.  Boot
    Android again and read ``/sys/fs/pstore`` (the vendor kernel uses the
    same region).  If it is empty, the kernel never reached ramoops
    init - suspect LK, the boot image or a hang in early init.

expdb
    LK and GenieZone logs are stored in the ``expdb`` partition and can
    be read from Android with root access.

The ``bootopt=64S3,32N2,64N2`` argument must be preserved: LK uses it to
configure the CPU bring-up.


Building
========

The NDK clang 17 fails on 7.3 (asm goto in ``kernel/futex/core.c`` and
``net/core/scm.c``); use the in-tree Neutron clang 24:

.. code-block:: sh

   export PATH=/mnt/project-mainline/toolchains/neutron-clang/bin:$PATH
   make O=/tmp/opencode/build-verify ARCH=arm64 LLVM=1 mt6889_defconfig
   make O=/tmp/opencode/build-verify ARCH=arm64 LLVM=1 -j8 Image dtbs

Artifacts:

* ``arch/arm64/boot/Image``
* ``arch/arm64/boot/dts/mediatek/mt6889-oplus-20131.dtb``
* ``arch/arm64/boot/dts/mediatek/mt6889-oplus-20131-recovery.dtb``
* ``arch/arm64/kernel/mt6889-board.dtb`` (linked into Image)


Packaging a recovery image
==========================

Use AIK-Linux to unpack and repack the stock recovery image.  The
recipe that produced ``recovery-mt6889.img``:

1. keep ``recovery.img-dtb`` and ``recovery.img-recovery_dtbo`` from the
   stock image byte-for-byte;
2. replace ``recovery.img-kernel`` with the gzipped ``Image``, after
   setting ``text_offset = 0x80000`` and normalizing the gzip header;
3. set a cmdline that keeps ``bootopt`` and adds
   ``console=tty0 console=ttyS0,921600n8 earlycon=mtk8250,mmio32,0x11002000``;
4. repack and check the result is no larger than the 64 MiB stock image.

The board tree is *not* placed in the boot image; it is already inside
the kernel.


Known gaps and next steps
=========================

1. Boot test with the new recovery image and read pstore afterwards.
2. Power domain topology: dump ``pm_genpd_summary`` from the running
   vendor kernel, then add a ``power-controller`` tree.
3. Display: either import the vendor DRM/MML stack (as the MT6893
   project did) or add MT6889 MMSYS/MUTEX/DSI data to mainline
   ``mtk-drm``.  The panel is a Samsung ANA6705 with an OCP2130 gate IC.
4. USB gadget console initramfs, using the MT6891-Mainline recovery
   branch once its Alpine assets are available.
5. CPU supplies and CCI devfreq.
6. UFS, GPU, WiFi/BT, audio, camera, modem - all vendor-only today.


References
==========

* MT6891-Mainline kernel reference:
  https://github.com/MT6891-Mainline/linux
* MT6891-Mainline support repository (stock DTB, docs, patches):
  https://github.com/MT6891-Mainline/support
* MT6891-Mainline initramfs:
  https://github.com/MT6891-Mainline/initramfs
* MT6891-Mainline device documentation:
  https://github.com/MT6891-Mainline/docs
* OPPO MT6889 kernel tree: ``android_kernel_oppo_mt6889``
* S6SY792 over SPI discussion:
  https://github.com/derekross/linux-omamobile/pull/8
