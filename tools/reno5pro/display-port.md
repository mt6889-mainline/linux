# From LK scanout to DRM on CPH2201

The local Chopin tree at db705ec9e uses the downstream MediaTek display
stack. The useful starting point for the Reno5 Pro is the MT6885 display
path in that stack, together with the OPPO panel sequence and the live
CPH2201 device tree. Keep the LK console available until an independent
DRM build can drive a new buffer, suspend and resume.

## What the five Chopin commits supply

| Commit | Effect on the display port |
| --- | --- |
| c5d93af33 | Switches the MediaTek DRM build to mediatek_v2 and MML when DRM_MEDIATEK_V2 is selected. Includes a K10A panel and unrelated Panfrost changes. |
| 5846e68d7 | Adds the vendor CMDQ mailbox, helpers and platform files among hundreds of other drivers. Its misc/mediatek/iommu contribution is a debug header. |
| 9380280fb | Adds vendor interfaces for GCE, MML, mailbox, SMI and display. Event numbers and mailbox cells must agree with the driver that consumes them. |
| dc1766e4d | Builds mtk-smi-downstream.c with DRM_MEDIATEK_V2 and changes the legacy driver. Also touches RPMsg, PHY, wakeup and other platform code. |
| 6aa9f2217 | Clears a newly allocated DRM fbdev DMA buffer before its first scanout. The LK console already has a visible buffer. Clearing that buffer would erase the console. |

The later 7f9b2f9a2 removes the MT6895 CMDQ platform file, MML topology
and binding headers. The MMSYS routing tables, mutex and SoC mailbox are
in 8c12d03a1. The board description and shutdown workaround also live
outside the five commits, in 71f426d61 and 38648736c. The diff from
b3bcf04de to db705ec9e leaves drivers/iommu and drivers/mailbox unchanged.
The extended GCE driver lives under drivers/misc/mediatek/cmdq/mailbox.

## Hardware and interfaces

* In mediatek_v2/mtk_drm_drv.c, mt6885_mtk_ddp_main and its dual path
  describe paired overlays, RDMA and colour stages. On CPH2201 the active
  OVL0_2L and OVL1_2L are at 0x14001000 and 0x14101000. The two pipes
  share DSI0 at 0x1400e000. MMSYS is at 0x14116000, the mutex is at
  0x14117000 and the DSC wrapper is at 0x14124000.
* The OPPO 4.19 driver in drivers/gpu/drm/panel, named
  oplus20131_samsung_ana6705_1080p_dsi_cmd.c, defines a 1080 by 2400
  command-mode panel with two 540 by 30 DSC slices per slice row. Its
  two mode clocks are 163530 and 251505 kHz. Start with the first mode.
  The live panel node uses GPIOs 41, 42 and 29 for PM enable, reset and
  bias, respectively, plus MT6360 LDO3 at 3 V. Preserve LK state until
  the power sequence, PHY, DSC parameters and TE trigger are available.
* OPPO and Chopin use GCE v4 with 24 threads and address shift 3 for
  MT6885. Chopin selects v5 for MT6895. The display engine is at
  0x10228000 on SPI 203 and the media engine is at 0x10318000 on SPI 205.
  Vendor mailbox clients specify thread, timeout and priority. The 7.4
  mailbox binding takes thread and priority. A copied three-cell entry
  would give the timeout field the wrong meaning. The SoC mailbox and
  RPMsg transport are separate from display CMDQ.
* The Reno5 Pro build already binds the 7.4 SMI common driver and two
  display larbs. Keep a single owner for each block. The MT6893 IOMMU
  driver in 7.4 expects mediatek,mt6893-iommu-mm. The downstream
  mediatek,iommu_v0 nodes do not establish an equivalent mapping. Verify
  port IDs, address windows and buffer reachability before enabling
  translation on either live overlay. A registered SMI driver alone
  gives no evidence of IOMMU translation.

## Handoff tests

1. Boots 26 and 27 verified the display GCE with a completion interrupt
   and a bounded
   wait for DSI0 frame completion. All 30 and 29 frames completed,
   respectively, including updates after suspend-to-idle.
2. Validate the MT6885 route selectors and both mutex module masks against
   the live path. Keep existing SMI and Panfrost. MML post-processing can
   wait until basic scanout works.
3. Stage a new DMA buffer containing a known pattern. Verify its address
   on both pipes, then stop LK refresh before DRM touches the mutex or
   DSI host. Test one atomic flip, TE, frame completion and underflow.
4. Verify cold panel initialization, brightness, blanking and repeated
   suspend and resume. Exercise reboot to LK with a visible console.
   Check the panel after a power cycle before enabling deep sleep.
