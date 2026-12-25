// SPDX-License-Identifier: GPL-2.0-only
/* LK relays the low log_store window to expdb on a subsequent warm boot. */
#include <linux/console.h>
#include <linux/init.h>
#include <linux/of_address.h>
#include <linux/sizes.h>

#include <asm/cacheflush.h>
#include <asm/memory.h>

/* The first 2 KiB hold the firmware log header. */
#define LK_LOG_OFFSET	0x800
#define LK_LOG_SIZE	(SZ_64K - LK_LOG_OFFSET)

static char *lk_log;
static size_t lk_pos;

static void lk_log_write(struct console *con, const char *s, unsigned int len)
{
	if (len >= LK_LOG_SIZE)
		return;
	if (lk_pos + len >= LK_LOG_SIZE)
		lk_pos = 0;
	memcpy(lk_log + lk_pos, s, len);
	dcache_clean_poc((unsigned long)lk_log + lk_pos,
			 (unsigned long)lk_log + lk_pos + len);
	lk_pos += len;
}

static struct console lk_console = {
	.name = "lklog",
	.write = lk_log_write,
	.flags = CON_ENABLED | CON_PRINTBUFFER,
	.index = -1,
};

static int __init lk_log_init(void)
{
	struct device_node *np;
	struct resource res;
	int ret;

	if (!of_machine_is_compatible("oppo,cph2201"))
		return 0;
	np = of_find_compatible_node(NULL, NULL, "mediatek,log_store");
	if (!np)
		return 0;
	ret = of_address_to_resource(np, 0, &res);
	if (!ret && res.start == 0x7ffbf000 && resource_size(&res) == SZ_256K &&
	    !of_property_read_bool(np, "no-map")) {
		lk_log = __va(res.start + LK_LOG_OFFSET);
		register_console(&lk_console);
	}
	of_node_put(np);
	return 0;
}
early_initcall(lk_log_init);
