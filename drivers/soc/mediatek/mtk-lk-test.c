// SPDX-License-Identifier: GPL-2.0-only
/* Timed CPH2201 boot tests and suspend diagnostics. */
#include <linux/init.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/suspend.h>
#include <linux/syscore_ops.h>
#include <linux/timer.h>

#define SPM_BK_WAKE_EVENT	0x634
#define SPM_BK_VTCXO_DUR	0x638
#define SPM_BK_PCM_TIMER	0x640
#define PCM_WDT_LATCH_SPARE_0	0x84c
#define PCM_WDT_LATCH_SPARE_1	0x850

static bool timed_test __initdata;
static struct timer_list deadline;
static u32 pcm_before;
static bool pcm_valid;

/*
 * The MT6885 SPM latches the last sleep and 26 MHz off durations in 32 kHz
 * ticks. Sample with the other CPUs offline so an idle transition cannot
 * overwrite the record. Keep the old value to detect stale reports.
 */
static int lk_test_suspend(void *data)
{
	pcm_valid = !regmap_read(data, SPM_BK_PCM_TIMER, &pcm_before);
	return 0;
}

static void lk_test_resume(void *data)
{
	u32 timer, xo, wake, debug0, debug1;

	if (pm_suspend_target_state != PM_SUSPEND_MEM || !pm_resume_via_firmware())
		return;

	if (!pcm_valid || regmap_read(data, SPM_BK_PCM_TIMER, &timer) ||
	    regmap_read(data, SPM_BK_VTCXO_DUR, &xo) ||
	    regmap_read(data, SPM_BK_WAKE_EVENT, &wake) ||
	    regmap_read(data, PCM_WDT_LATCH_SPARE_0, &debug0) ||
	    regmap_read(data, PCM_WDT_LATCH_SPARE_1, &debug1)) {
		pr_warn("CPH2201 SPM sleep record unavailable\n");
		return;
	}

	pr_info("CPH2201 SPM deep PCM %u->%u XO-off %u wake 0x%x debug 0x%x/0x%x\n",
		pcm_before, timer, xo, wake, debug0, debug1);
}

static const struct syscore_ops lk_test_ops = {
	.suspend = lk_test_suspend,
	.resume = lk_test_resume,
};

static struct syscore lk_test_syscore = {
	.ops = &lk_test_ops,
};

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

	if (IS_ENABLED(CONFIG_SUSPEND)) {
		map = syscon_regmap_lookup_by_compatible("mediatek,mt6893-scpsys");
		if (IS_ERR(map))
			return PTR_ERR(map);
		lk_test_syscore.data = map;
		register_syscore(&lk_test_syscore);
	}
	return 0;
}
subsys_initcall(lk_test_init);
