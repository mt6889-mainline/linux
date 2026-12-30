/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_LINUX_FP_ILLUMINATION_H
#define _UAPI_LINUX_FP_ILLUMINATION_H

#include <linux/ioctl.h>
#include <linux/types.h>

/*
 * One exclusive, transferable descriptor controls fingerprint illumination.
 * The compositor draws the sensor spot and surrounding dim layer. Enabling
 * requires a powered display. Final close, blank and a bounded timeout restore
 * normal panel mode. No DSI payloads or biometric data are exposed.
 */
struct fp_illumination_info {
	__u32 version;
	__u32 panel_width;
	__u32 panel_height;
	__u32 max_duration_ms;
	__u32 enabled;
	__u32 panel_on;
	char compatible[40];
};

#define FP_ILLUMINATION_GET_INFO _IOR('a', 0, struct fp_illumination_info)
#define FP_ILLUMINATION_SET _IOW('a', 1, __u32)

#endif
