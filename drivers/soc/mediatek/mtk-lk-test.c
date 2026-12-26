// SPDX-License-Identifier: GPL-2.0-only
/* Last resort for timed CPH2201 images that stall before PID 1. */
#include <linux/init.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/timer.h>

static bool timed_test __initdata;
static struct timer_list deadline;

static int __init lk_test_setup(char *arg)
{
	timed_test = true;
	return 1;
}
__setup("reno5pro_lk_test", lk_test_setup);

static void lk_test_expired(struct timer_list *timer)
{
	/* A stalled probe may hold a device lock needed by device_shutdown(). */
	emergency_restart();
}

static int __init lk_test_init(void)
{
	struct device_node *mode;
	struct regmap *map;
	u32 offset, mask, magic;
	int ret;

	if (!timed_test || !of_machine_is_compatible("oppo,cph2201"))
		return 0;

	/* Emergency restarts skip the normal reboot mode notifier. Use the
	 * same volatile watchdog bits as an orderly reboot to the bootloader.
	 */
	mode = of_find_compatible_node(NULL, NULL, "syscon-reboot-mode");
	if (!mode)
		return -ENODEV;
	map = syscon_node_to_regmap(mode->parent);
	ret = of_property_read_u32(mode, "offset", &offset) ||
	      of_property_read_u32(mode, "mask", &mask) ||
	      of_property_read_u32(mode, "mode-bootloader", &magic);
	of_node_put(mode);
	if (IS_ERR(map) || ret || offset != 0x24 || mask != 0xf || magic != 3)
		return -EINVAL;
	ret = regmap_update_bits(map, offset, mask, magic);
	if (ret)
		return ret;
	timer_setup(&deadline, lk_test_expired, 0);
	mod_timer(&deadline, jiffies + 75 * HZ);
	pr_info("CPH2201 timed test armed for LK restart in 75 seconds\n");
	return 0;
}
subsys_initcall(lk_test_init);
