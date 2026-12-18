// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal OPPO display glue for the ANA6705 panel.
 *
 * The vendor panel driver talks to OPPO's display and fingerprint
 * extensions: device info registration, panel export, brightness
 * bookkeeping and fingerprint timing.  None of that infrastructure
 * exists in mainline, so provide the smallest definitions that keep the
 * panel driver self-contained until those userspace-facing pieces are
 * actually ported.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <drm/drm_panel.h>

unsigned long oplus_display_brightness;
unsigned long oplus_max_normal_brightness = 2047;
unsigned long seed_mode;
int power_mode;
bool oplus_fp_notify_down_delay;

int oplus_export_drm_panel(struct drm_panel *panel)
{
	return 0;
}

int dsi_panel_parse_panel_power_cfg(void *panel_vol)
{
	return 0;
}

int register_device_proc(char *name, char *version, char *vendor)
{
	return 0;
}
