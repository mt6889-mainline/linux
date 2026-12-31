// SPDX-License-Identifier: GPL-2.0-only
/* Complete the MT6885 CPU power-down sequence on a surviving CPU. */
#include <linux/arm-smccc.h>
#include <linux/cpuhotplug.h>
#include <linux/init.h>
#include <linux/of.h>
#include <linux/psci.h>
#include <linux/soc/mediatek/mtk_sip_svc.h>
#include <uapi/linux/psci.h>

#include <asm/smp_plat.h>

static int mt6885_cpu_dead(unsigned int cpu)
{
	unsigned long mpidr = cpu_logical_map(cpu);
	unsigned int core = MPIDR_AFFINITY_LEVEL(mpidr, 1);
	struct arm_smccc_res res;

	/* Never request a power cut if PSCI failed to park the target. */
	if (psci_ops.affinity_info(mpidr, 0) != PSCI_0_2_AFFINITY_LEVEL_OFF)
		return 0;

	arm_smccc_smc(MTK_SIP_POWER_DOWN_CORE, core, 0, 0, 0, 0, 0, 0, &res);
	if (res.a0)
		pr_warn_ratelimited("MT6885: CPU%u power down returned %ld\n",
				    cpu, (long)res.a0);

	return 0;
}

static int __init mt6885_cpuhp_init(void)
{
	int ret;

	if (!of_machine_is_compatible("mediatek,mt6885") || !psci_ops.affinity_info)
		return 0;

	ret = cpuhp_setup_state_nocalls(CPUHP_BP_PREPARE_DYN,
					"soc/mediatek/mt6885:dead", NULL,
					mt6885_cpu_dead);
	return ret < 0 ? ret : 0;
}
subsys_initcall(mt6885_cpuhp_init);
