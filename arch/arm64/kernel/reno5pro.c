// SPDX-License-Identifier: GPL-2.0-only
/* Preserve LK's runtime memory map without probing downstream devices. */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/libfdt.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "reno5pro.h"

extern const unsigned char __dtb_reno5pro_board_begin[];
static u8 board[SZ_128K] __initdata __aligned(8);

static int __init copy_prop(const void *lk, int from, int to, const char *name)
{
	const void *data;
	int len;

	data = fdt_getprop(lk, from, name, &len);
	if (!data)
		return len;
	return fdt_setprop(board, to, name, data, len);
}

static int __init set_size(int node, const char *name, u32 value)
{
	fdt32_t cell = cpu_to_fdt32(value);

	return fdt_setprop(board, node, name, &cell, sizeof(cell));
}

static bool __init samsung_panel(const void *lk, int chosen)
{
	static const char name[] = "oppo20131_samsung_ana6705_1080p_dsi_cmd";
	const char *lfb;
	int len;

	/* LK packs the panel name after five little-endian words. */
	lfb = fdt_getprop(lk, chosen, "atag,videolfb", &len);
	return lfb && len >= 20 + (int)sizeof(name) &&
	       !memcmp(lfb + 20, name, sizeof(name));
}

/* LK allocates all three modem windows and may renumber the mblocks. */
static const char * const md_regions[] __initconst = {
	"mediatek,ccci_tag_mem", "mediatek,ap_md_nc_smem", "mediatek,ap_md_c_smem",
};

static int __init import_modem(const void *lk, const fdt32_t *handles)
{
	static const char * const props[] = {
		"mediatek,md_product_name_model_id", "mediatek,md_drdi_rf_set_idx",
	};
	int attrs, modem, i, len;

	/* Leave MD1 disabled if LK did not describe this modem completely. */
	attrs = fdt_node_offset_by_compatible(lk, -1, "mediatek,md_attr_node");
	if (attrs < 0)
		return 0;
	for (i = 0; i < ARRAY_SIZE(md_regions); i++)
		if (!handles[i])
			return 0;
	for (i = 0; i < ARRAY_SIZE(props); i++)
		if (!fdt_getprop(lk, attrs, props[i], &len) || len != sizeof(fdt32_t))
			return 0;

	/* Adding reservations may have moved the modem node. */
	modem = fdt_node_offset_by_compatible(board, -1, "mediatek,mt6885-ccci");
	for (i = 0; i < ARRAY_SIZE(props); i++)
		if (copy_prop(lk, attrs, modem, props[i]))
			return -EINVAL;
	if (fdt_setprop(board, modem, "memory-region", handles,
			ARRAY_SIZE(md_regions) * sizeof(*handles)))
		return -EINVAL;
	return fdt_setprop_string(board, modem, "status", "okay");
}

static int __init import_memory(const void *lk, int chosen)
{
	int src = fdt_path_offset(lk, "/reserved-memory");
	int dst = fdt_path_offset(board, "/reserved-memory");
	fdt32_t md_handles[ARRAY_SIZE(md_regions)] = {};
	int i, n, node, len, count = 0;
	int modem = fdt_node_offset_by_compatible(board, -1, "mediatek,mt6885-ccci");
	bool have_fb = false;
	u64 base, size;

	if (src < 0 || dst < 0)
		return -EINVAL;

	fdt_for_each_subnode(i, lk, src) {
		const fdt64_t *reg = fdt_getprop(lk, i, "reg", &len);
		const char *name = fdt_get_name(lk, i, NULL);
		bool pstore;

		/* Size-only pools are for disabled vendor peripherals. */
		if (!reg)
			continue;
		if (!name || len < 16 || len % 16)
			return -EINVAL;
		base = fdt64_ld(reg);
		size = fdt64_ld(reg + 1);
		pstore = !fdt_node_check_compatible(lk, i, "mediatek,pstore") &&
			 size == 0xe0000;
		node = fdt_add_subnode(board, dst, name);
		if (node < 0 || fdt_setprop(board, node, "reg", reg, len))
			return -EINVAL;
		if (fdt_getprop(lk, i, "no-map", NULL) &&
		    fdt_setprop_empty(board, node, "no-map"))
			return -EINVAL;
		if (!fdt_node_check_compatible(lk, i, "mediatek,log_store") &&
		    copy_prop(lk, i, node, "compatible"))
			return -EINVAL;
		if (pstore &&
		    (fdt_setprop_string(board, node, "compatible", "ramoops") ||
		     set_size(node, "record-size", 0x10000) ||
		     set_size(node, "console-size", 0x40000) ||
		     set_size(node, "pmsg-size", 0x10000)))
			return -EINVAL;
		if (!fdt_node_check_compatible(lk, i, "mediatek,framebuffer") &&
		    base == 0x77110000 && size >= 3 * 0x9f6000) {
			have_fb = true;
			if (fdt_setprop_empty(board, node, "no-map"))
				return -EINVAL;
		}
		if (modem >= 0 && fdt_getprop(lk, i, "no-map", NULL)) {
			for (n = 0; n < ARRAY_SIZE(md_regions); n++) {
				u32 handle;

				if (fdt_node_check_compatible(lk, i, md_regions[n]))
					continue;
				if (md_handles[n] || fdt_generate_phandle(board, &handle) ||
				    set_size(node, "phandle", handle))
					return -EINVAL;
				md_handles[n] = cpu_to_fdt32(handle);
			}
		}
		count++;
	}
	if (i != -FDT_ERR_NOTFOUND || !count)
		return -EINVAL;
	if (modem >= 0 && import_modem(lk, md_handles))
		return -EINVAL;
	if (have_fb && samsung_panel(lk, chosen)) {
		node = fdt_path_offset(board, "/display-subsystem");
		if (node >= 0) {
			int dest = fdt_path_offset(board, "/chosen");

			if (copy_prop(lk, chosen, dest, "atag,videolfb"))
				return -EINVAL;
			node = fdt_path_offset(board, "/display-subsystem");
		} else {
			node = fdt_path_offset(board, "/soc/display-refresh@1400e000");
		}
		if (fdt_setprop_string(board, node, "status", "okay"))
			return -EINVAL;
	}
	n = fdt_num_mem_rsv(lk);
	if (n < 0)
		return n;
	for (i = 0; i < n; i++) {
		if (fdt_get_mem_rsv(lk, i, &base, &size) ||
		    fdt_add_mem_rsv(board, base, size))
			return -EINVAL;
	}
	return 0;
}

/* Only the two LVTS calibration banks are needed from LK's device info. */
static int __init import_lvts(const void *lk, int chosen)
{
	static const char * const domains[] = {
		"mediatek,mt6893-lvts-ap", "mediatek,mt6893-lvts-mcu",
	};
	const u8 *data;
	u8 calib[22 * sizeof(u32)];
	int i, len, node;

	data = fdt_getprop(lk, chosen, "atag,devinfo", &len);
	/* One little-endian word count followed by the indexed fuse words. */
	if (!data || len < 209 * sizeof(u32) ||
	    get_unaligned_le32(data) < 208)
		return 0;
	data += sizeof(u32);
	memcpy(calib, data + 116 * sizeof(u32), 4 * sizeof(u32));
	memcpy(calib + 4 * sizeof(u32), data + 190 * sizeof(u32), 18 * sizeof(u32));
	for (i = 0; i < ARRAY_SIZE(domains); i++) {
		node = fdt_node_offset_by_compatible(board, -1, domains[i]);
		if (node < 0 || fdt_setprop(board, node, "mediatek,lvts-calibration",
					    calib, sizeof(calib)) ||
		    fdt_setprop_string(board, node, "status", "okay"))
			return -EINVAL;
	}
	return 0;
}

/* Pass only the MT6885 VCORE bin and the rates trained by LK. */
static int __init import_dram(const void *lk, int chosen)
{
	const u8 *fuses;
	const fdt32_t *rates;
	int src, dst, len;
	u32 bin;

	src = fdt_node_offset_by_compatible(lk, -1, "mediatek,mt6885-dramc");
	dst = fdt_node_offset_by_compatible(board, -1, "mediatek,mt6885-dvfsrc");
	if (src < 0 || dst < 0)
		return 0;

	fuses = fdt_getprop(lk, chosen, "atag,devinfo", &len);
	if (!fuses || len < 136 * sizeof(u32) || get_unaligned_le32(fuses) < 135)
		return 0;
	bin = get_unaligned_le32(fuses + 135 * sizeof(u32)) & 7;

	rates = fdt_getprop(lk, src, "freq_step", &len);
	if (!rates || len != 7 * sizeof(*rates))
		return 0;
	if (set_size(dst, "mediatek,vcore-bin", bin) ||
	    fdt_setprop(board, dst, "mediatek,dram-rates", rates, len))
		return -EINVAL;
	return 0;
}

void __init reno5pro_fixup_fdt(void *lk)
{
	int chosen, dest;

	if (fdt_check_header(lk) || fdt_node_check_compatible(lk, 0, "mediatek,MT6885"))
		return;

	/* Work on a private copy until all firmware reservations are in place. */
	if (fdt_open_into(__dtb_reno5pro_board_begin, board, sizeof(board)))
		goto fail;
	chosen = fdt_path_offset(lk, "/chosen");
	dest = fdt_path_offset(board, "/chosen");
	if (copy_prop(lk, chosen, dest, "linux,initrd-start") ||
	    copy_prop(lk, chosen, dest, "linux,initrd-end") ||
	    copy_prop(lk, fdt_path_offset(lk, "/memory"),
		      fdt_path_offset(board, "/memory@40000000"), "reg") ||
	    import_memory(lk, chosen) || import_lvts(lk, chosen) ||
	    import_dram(lk, chosen) ||
	    fdt_pack(board) ||
	    fdt_totalsize(board) > fdt_totalsize(lk))
		goto fail;

	memcpy(lk, board, fdt_totalsize(board));
	pr_info("CPH2201: imported LK memory reservations and initrd\n");
	return;
fail:
	pr_err("CPH2201: incomplete LK handoff, keeping vendor FDT\n");
}
