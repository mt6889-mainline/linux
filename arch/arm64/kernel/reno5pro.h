/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __ARM64_RENO5PRO_H
#define __ARM64_RENO5PRO_H

#ifdef CONFIG_MTK_RENO5PRO_LK
void __init reno5pro_fixup_fdt(void *fdt);
#else
static inline void reno5pro_fixup_fdt(void *fdt) { }
#endif

#endif
