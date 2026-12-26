# CPH2201 port references

The local Xaga tree has 265 commits from Linux 7.3.6 (1a0388846138) to
b4570b9b063b including Rubens merges. Chopin has 80 from Linux 7.3.3
(b3bcf04de) to db705ec9e. These are the useful changes by subsystem.
Use OPPO project 20255 wiring, calibration and firmware on the handset.

## Display and USB

* Xaga 66c92bf5d995 commits dirty framebuffers. f05642c16440 orders
  panel blanking after the final transfer. 88701c2c1871 retires the
  boot layer. Verify the DSI transaction on every update, including
  a userspace flip and resume, before replacing LK's layer addresses.
  Chopin 38648736c skips a disable commit at reboot. Keep the display
  stable through the return to LK. Both Xiaomi panel sequences differ
  from the OPPO oplus20131 Samsung ANA6705. LM36273 is inapplicable.
* For dual-role USB, review Chopin ebbcf6259, 59650a489 and bb8fe70d1.
  The latter quiesces QMU, serializes role changes and stops xHCI while
  the port belongs to the gadget. Check MT6360 I2C timeout handling on
  bus 5, GPIO 25 and the FSA4480 at 6-0042. Verify the actual MP2650
  boost path before enabling source VBUS. Xaga 5220ee9af0de and
  5db848c0c6d8 describe role ownership. Its MT6375 current limits,
  wakeup registers and default host role do not apply to CPH2201.
  Exercise ACM and storage after detach, host mode and a second attach.

## Power and performance

Xaga 7d83543f875b allows idle multimedia domains to power down after
boot. Chopin lists only audio in the generic power controller in
mt6893.dtsi. The Reno5 Pro needs MDP as a parent for three codec
domains. See the MDP links to VDEC2, VENC and VENC_CORE1 in OPPO's
6.12 mtk-scpsys-mt6893.c. The OPPO 4.19 clk-mt6885-pg.c restores
SMI0, SMI1, SMI2 and APMCU GALS with a write of 0x1112 to MDP_CG_CLR1
in enable_subsys_hwcg(). Restore those gates before bringing up a
child. On wake, keep the shared MM and MM2 protection bits held by
other domains that are still off.

Chopin 7d6d196fa and 4279707b6 provide PMIF and LVTS references. The
Reno5 Pro already imports the live thermal calibration. 12c8d724d and
6c366e879 cover clock switching and serialized CPU/CCI regulator votes.
Check each shared rail and intermediate parent before moving beyond
post-PLL dividers. Android reports 16 points per domain with maxima
of 2000, 2600 and 1540 MHz for little, big and CCI. Xaga 660612596dd5
uses a DRAM floor. Establish the MT6885 DVFSRC firmware interface first.

Chopin 374e71486 reads 14 EEM words and merges two big banks. OPPO's
4.19 eem_v2/mt6885/mtk_eem.c reads 18 words starting at 50, using
segment 30. The saved LK data selects segment 0x10 and CPU_L_HI_SPEC 2.
Big high uses word 55 with DC data from word 63. Word 52 is empty.
OPPO assigns CCI bank 2 and big high bank 3. Import only required
fields, reject missing calibration, and compare a measurement-only run
against Android's per-bank tables before changing OPP voltages.

## Connectivity and peripherals

* Chopin 5846e68d7 has MT6885 conninfra, Gen4m WLAN, MT66xx BT and
  BTIF. c0e00b1a1 only changes Bluetooth HCI. 9380280fb and dc1766e4d
  provide supporting platform interfaces. Check 8e3cadde1 and afb790911
  for wake and address handling. Use OPPO's soc3_0 firmware and its own
  calibration. Xaga 889634aa73eb and 150726c051a6 show how to avoid
  blocking boot on missing firmware or BTIF. Bring up conninfra before
  GNSS, whose MT6885 node also uses separate memory and L1/L5 pins.
* Xaga 7326d2dd35ac, 53a8a7f7002d, 8e490cdb9744 and 55c861fdc39b
  trace SCP startup through sample delivery to IIO. Match OPPO's SCP
  shared memory and sensor protocol first. Android reports a BMI160,
  AKM09918 and TCS3701 behind the hub. Validate raw axes before using
  1ddf76997bcb for heading. No barometer appeared in the sensor list.
* Xaga 55269bafbc7f and 72eedc9cc941 cover AW8697 force feedback and
  auto-braking. OPPO uses 9-005a, reset GPIO 110, IRQ GPIO 8 and actuator
  ID 832. Verify the OPPO waveform and tuning before playback. Stock
  LED class exposes LCD brightness and vibration only. Do not assume
  the MT6360 RGB sinks connect to a physical notification light.
* Xaga af1f16b0bd33, 6c79beb031cd and 95a3a2741457 address TFA98xx
  controls, MTKAIF mic pin lifetime and TDM. The Reno5 Pro has an NXP
  device at 6-0034 with GPIO 111 and an MT6359 codec. Trace OPPO routing
  and DSP profile before powering the speaker. Chopin 90e6efe20 uses
  a different amplifier. Check PCM samples independently of registration.
* The OPPO device tree has a VCU at 0x16000000. Xaga a8dedf1aa3c0,
  95a3b8401641 and 053c447ca4eb target VCP and MML. Establish the VCU
  interface, IOMMU port mappings, SMI votes and DMA ownership before
  attempting codec buffers. Use Xaga c02a9990ba66 as a test reference.
