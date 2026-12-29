// SPDX-License-Identifier: GPL-2.0
/*
 * MT6893 (chopin) Mali-G77 MC9 Valhall r32p1 platform glue for GKI 6.18.
 * Delegates GPU clock & voltage scaling directly to chopin-mfg (350..836 MHz,
 * VGPU 550..662.5 mV) via standard CCF + responsive devfreq simple_ondemand.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/devfreq_cooling.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_opp.h>
#include <linux/pm_runtime.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <mali_kbase.h>
#include <mali_kbase_defs.h>
#include <mali_kbase_config.h>
#include "mali_kbase_config_platform.h"

extern int chopin_ged_init(void);
extern void chopin_ged_exit(void);

/* Strong imports keep the clock provider loaded across autosuspend. */
extern int chopin_mfg_power_on(void);
extern int chopin_mfg_power_off(void);
extern u32 chopin_mfg_get_cur_freq(void);
extern u32 chopin_mfg_get_cur_volt(void);

struct chopin_pm {
	bool forced;
};

static int pm_callback_power_on(struct kbase_device *kbdev)
{
	struct chopin_pm *pm = kbdev->platform_context;
	int ret;

	/* JM calls power_on on system resume when power_resume is NULL.
	 * This retains its normal GPU reset and MMU restoration path.
	 */
	if (pm->forced) {
		pm->forced = false;
		ret = pm_runtime_force_resume(kbdev->dev);
		if (ret)
			dev_err(kbdev->dev, "forced resume failed: %d\n", ret);
	}
	/* A failed force-resume leaves runtime PM enabled and suspended.
	 * A normal get can retry it. Drop the usage count on every failure.
	 */
	ret = pm_runtime_resume_and_get(kbdev->dev);
	if (ret < 0)
		return ret;
	return 1;
}

static void pm_callback_power_off(struct kbase_device *kbdev)
{
	/* Linux 6.18 marks last_busy inside the autosuspend put. */
	pm_runtime_put_autosuspend(kbdev->dev);
}

static void pm_callback_power_suspend(struct kbase_device *kbdev)
{
	struct chopin_pm *pm = kbdev->platform_context;
	int ret;

	/* The autosuspend timer may still be pending as the system freezes. */
	ret = pm_runtime_force_suspend(kbdev->dev);
	pm->forced = !ret;
	if (ret)
		dev_err(kbdev->dev, "forced suspend failed: %d\n", ret);
}

static int pm_callback_runtime_init(struct kbase_device *kbdev)
{
	struct chopin_pm *pm;
	int ret;

	pm = devm_kzalloc(kbdev->dev, sizeof(*pm), GFP_KERNEL);
	if (!pm)
		return -ENOMEM;
	kbdev->platform_context = pm;
	/* kbase reads GPU_ID before the first autosuspend. Get the initial
	 * reference here, where the probe can propagate a power-up failure.
	 */
	ret = chopin_mfg_power_on();
	if (ret)
		return ret;
	ret = pm_runtime_set_active(kbdev->dev);
	if (ret) {
		chopin_mfg_power_off();
		return ret;
	}
	pm_runtime_set_autosuspend_delay(kbdev->dev, 200);
	pm_runtime_use_autosuspend(kbdev->dev);
	pm_runtime_enable(kbdev->dev);
	return 0;
}

static void pm_callback_runtime_term(struct kbase_device *kbdev)
{
	struct chopin_pm *pm = kbdev->platform_context;

	if (!pm->forced) {
		pm_runtime_disable(kbdev->dev);
		if (!pm_runtime_status_suspended(kbdev->dev))
			chopin_mfg_power_off();
	}
	pm_runtime_dont_use_autosuspend(kbdev->dev);
	pm_runtime_set_suspended(kbdev->dev);
	kbdev->platform_context = NULL;
}

static int pm_callback_runtime_on(struct kbase_device *kbdev)
{
	int ret;

	/* MFG publishes a reference only after confirming both rails,
	 * all domains and the clock. Keep subsequent attempts possible:
	 * runtime PM latches most other errors in dev->power.runtime_error.
	 */
	ret = chopin_mfg_power_on();
	if (ret == -ETIMEDOUT || ret == -EBUSY || ret == -EAGAIN) {
		usleep_range(100, 200);
		ret = chopin_mfg_power_on();
	}
	if (ret) {
		dev_err_ratelimited(kbdev->dev, "MFG runtime resume failed: %d\n", ret);
		return -EAGAIN;
	}
	return 0;
}

static void pm_callback_runtime_off(struct kbase_device *kbdev)
{
	int ret;

#ifdef CONFIG_MALI_DEVFREQ
	/* kbase_device_runtime_suspend has already queued devfreq_suspend_device.
	 * Drain that exact work before disabling the clock and its supplies.
	 */
	if (kbdev->devfreq && READ_ONCE(kbdev->devfreq_queue.workq))
		flush_work(&kbdev->devfreq_queue.work);
#endif
	ret = chopin_mfg_power_off();
	if (ret)
		dev_err_ratelimited(kbdev->dev, "MFG idle power-off failed: %d\n", ret);
}

struct kbase_pm_callback_conf pm_callbacks = {
	.power_on_callback = pm_callback_power_on,
	.power_off_callback = pm_callback_power_off,
	.power_suspend_callback = pm_callback_power_suspend,
	.power_resume_callback = NULL,
	.power_runtime_init_callback = pm_callback_runtime_init,
	.power_runtime_term_callback = pm_callback_runtime_term,
	.power_runtime_on_callback = pm_callback_runtime_on,
	.power_runtime_off_callback = pm_callback_runtime_off,
};

static struct kbase_platform_config mt6893_platform_config;

struct kbase_platform_config *kbase_get_platform_config(void)
{
	return &mt6893_platform_config;
}

int kbase_platform_early_init(void)
{
	return 0;
}

/* IPA & MTK platform glue symbols for GKI 6.18 standalone chopin_mali.ko */
struct devfreq_cooling_power kbase_ipa_power_model_ops = {};
int kbase_ipa_init(struct kbase_device *kbdev) { return 0; }
void kbase_ipa_term(struct kbase_device *kbdev) {}
void kbase_ipa_debugfs_init(struct kbase_device *kbdev) {}
void kbase_ipa_protection_mode_switch_event(struct kbase_device *kbdev) {}

unsigned int mt_gpufreq_get_cur_freq(void)
{
	return chopin_mfg_get_cur_freq();
}
unsigned int mt_gpufreq_get_cur_volt(void)
{
	/* MTK gpufreq reports units of 10 uV. */
	return chopin_mfg_get_cur_volt() / 10;
}
void mtk_GPU_STALL_RAW(unsigned int *raw, int idx) { if (raw) *raw = 0; }
int mtk_common_device_init(struct kbase_device *kbdev) { chopin_ged_init(); return 0; }
void mtk_common_device_term(struct kbase_device *kbdev) { chopin_ged_exit(); }
int mtk_platform_device_init(struct kbase_device *kbdev) { return 0; }
void mtk_platform_device_term(struct kbase_device *kbdev) {}
