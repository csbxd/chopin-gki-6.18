// SPDX-License-Identifier: GPL-2.0-only
// MT6893: retain EL2, the CPU and cluster. Only the timer policy changes.
#include <linux/cpuidle.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/of.h>
#include <asm/barrier.h>
#include <asm/cpuidle.h>
#include <asm/cpufeature.h>
#include <asm/sysreg.h>

static __cpuidle int chopin_wfi(struct cpuidle_device *dev,
			       struct cpuidle_driver *drv, int index)
{
#ifdef MODULE
	/* Same sequence as arm64/kernel/idle.c. cpu_do_idle is not exported. */
	struct arm_cpuidle_irq_context context;

	arm_cpuidle_save_irq_context(&context);
	dsb(sy);
	wfi();
	arm_cpuidle_restore_irq_context(&context);
#else
	cpu_do_idle();
#endif
	return index;
}

static struct cpuidle_driver chopin_idle = {
	.name = "chopin-wfi",
	.owner = THIS_MODULE,
	.safe_state_index = 0,
	.state_count = 2,
	.states = {
		{
			.name = "WFI",
			.desc = "ARM WFI, local timer",
			.enter = chopin_wfi,
			.exit_latency = 1,
			.target_residency = 1,
		}, {
			/* The idle core switches to broadcast timekeeping or
			 * falls back to state 0. In s2idle it freezes the tick
			 * on each CPU and restores it on the first interrupt.
			 */
			.name = "WFI-TIMER",
			.desc = "ARM WFI, local timer stopped",
			.enter = chopin_wfi,
			.enter_s2idle = chopin_wfi,
			.flags = CPUIDLE_FLAG_TIMER_STOP,
			.exit_latency = 50,
			.target_residency = 1500,
		}
	},
};

static int __init chopin_idle_init(void)
{
	struct device_node *psci_state;
	int ret;

	if (!of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-idle-wfi"))
		return 0;
	psci_state = of_find_compatible_node(NULL, NULL, "arm,idle-state");
	if (psci_state) {
		of_node_put(psci_state);
		pr_info("chopin-idle: arm,idle-state active in DT, keeping cpuidle-psci\n");
		return 0;
	}
	ret = cpuidle_register(&chopin_idle, NULL);
	pr_info("chopin WFI timer profile registration=%d\n", ret);
	return ret;
}
late_initcall(chopin_idle_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin retained WFI clockevent policy");
