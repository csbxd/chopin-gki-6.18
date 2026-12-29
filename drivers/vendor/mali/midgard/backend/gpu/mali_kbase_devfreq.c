// SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note
/*
 *
 * (C) COPYRIGHT 2014-2021 ARM Limited. All rights reserved.
 *
 * This program is free software and is provided to you under the terms of the
 * GNU General Public License version 2 as published by the Free Software
 * Foundation, and any use by you of this program is subject to the terms
 * of such GNU license.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, you can access it online at
 * http://www.gnu.org/licenses/gpl-2.0.html.
 *
 */

#include <mali_kbase.h>
#include <tl/mali_kbase_tracepoints.h>
#include <backend/gpu/mali_kbase_pm_internal.h>

#include <linux/of.h>
#include <linux/clk.h>
#include <linux/cpufreq.h>
#include <linux/devfreq.h>
#include <linux/jiffies.h>
#if IS_ENABLED(CONFIG_DEVFREQ_THERMAL)
#include <linux/devfreq_cooling.h>
#endif

#include <linux/version.h>
#include <linux/pm_opp.h>

/**
 * get_voltage() - Get the voltage value corresponding to the nominal frequency
 *                 used by devfreq.
 * @kbdev:    Device pointer
 * @freq:     Nominal frequency in Hz passed by devfreq.
 *
 * This function will be called only when the opp table which is compatible with
 * "operating-points-v2-mali", is not present in the devicetree for GPU device.
 *
 * Return: Voltage value in milli volts, 0 in case of error.
 */
static unsigned long get_voltage(struct kbase_device *kbdev, unsigned long freq)
{
	struct dev_pm_opp *opp;
	unsigned long voltage = 0;

#if KERNEL_VERSION(4, 11, 0) > LINUX_VERSION_CODE
	rcu_read_lock();
#endif

	opp = dev_pm_opp_find_freq_exact(kbdev->dev, freq, true);

	if (IS_ERR_OR_NULL(opp))
		dev_err(kbdev->dev, "Failed to get opp (%ld)\n", PTR_ERR(opp));
	else {
		voltage = dev_pm_opp_get_voltage(opp);
#if KERNEL_VERSION(4, 11, 0) <= LINUX_VERSION_CODE
		dev_pm_opp_put(opp);
#endif
	}

#if KERNEL_VERSION(4, 11, 0) > LINUX_VERSION_CODE
	rcu_read_unlock();
#endif

	/* Return the voltage in milli volts */
	return voltage / 1000;
}

void kbase_devfreq_opp_translate(struct kbase_device *kbdev, unsigned long freq,
	u64 *core_mask, unsigned long *freqs, unsigned long *volts)
{
	unsigned int i;

	for (i = 0; i < kbdev->num_opps; i++) {
		if (kbdev->devfreq_table[i].opp_freq == freq) {
			unsigned int j;

			*core_mask = kbdev->devfreq_table[i].core_mask;
			for (j = 0; j < kbdev->nr_clocks; j++) {
				freqs[j] =
					kbdev->devfreq_table[i].real_freqs[j];
				volts[j] =
					kbdev->devfreq_table[i].opp_volts[j];
			}

			break;
		}
	}

	/* If failed to find OPP, return all cores enabled
	 * and nominal frequency and the corresponding voltage.
	 */
	if (i == kbdev->num_opps) {
		unsigned long voltage = get_voltage(kbdev, freq);

		*core_mask = kbdev->gpu_props.props.raw_props.shader_present;

		for (i = 0; i < kbdev->nr_clocks; i++) {
			freqs[i] = freq;
			volts[i] = voltage;
		}
	}
}

static int
kbase_devfreq_target(struct device *dev, unsigned long *target_freq, u32 flags)
{
	struct kbase_device *kbdev = dev_get_drvdata(dev);
	struct dev_pm_opp *opp;
	unsigned long nominal_freq;
#if IS_ENABLED(CONFIG_REGULATOR)
	unsigned long prev_freqs[BASE_MAX_NR_CLOCKS_REGULATORS];
#endif
	unsigned long freqs[BASE_MAX_NR_CLOCKS_REGULATORS] = {0};
	unsigned long volts[BASE_MAX_NR_CLOCKS_REGULATORS] = {0};
	unsigned int i;
	u64 core_mask;

	nominal_freq = *target_freq;

#if KERNEL_VERSION(4, 11, 0) > LINUX_VERSION_CODE
	rcu_read_lock();
#endif
	opp = devfreq_recommended_opp(dev, &nominal_freq, flags);
#if KERNEL_VERSION(4, 11, 0) > LINUX_VERSION_CODE
	rcu_read_unlock();
#endif
	if (IS_ERR_OR_NULL(opp)) {
		dev_err(dev, "Failed to get opp (%ld)\n", PTR_ERR(opp));
		return PTR_ERR(opp);
	}
#if KERNEL_VERSION(4, 11, 0) <= LINUX_VERSION_CODE
	dev_pm_opp_put(opp);
#endif

	/* A regulator error can leave a clock at a new rate while the
	 * nominal OPP still refers to the old one. Reconcile each pair then.
	 */
	if (kbdev->nr_clocks == 1 && !kbdev->num_opps
#if IS_ENABLED(CONFIG_REGULATOR)
	    && !kbdev->nr_regulators
#endif
	   ) {
		/* Chopin's plain OPP table maps one-to-one to the MFG
		 * provider. It owns both supplies. Avoid a second OPP lookup
		 * just to retrieve a voltage that has no consumer here.
		 */
		if (kbdev->current_freqs[0] == nominal_freq &&
		    kbdev->clocks[0]) {
			/* MFG can withdraw its rate asynchronously if feedback
			 * is lost. Its NOCACHE recalc reads an atomic snapshot.
			 */
			if (clk_get_rate(kbdev->clocks[0]) != nominal_freq)
				kbdev->current_freqs[0] = 0;
			else if (kbdev->current_nominal_freq == nominal_freq) {
				*target_freq = nominal_freq;
				return 0;
			}
		}
		core_mask = kbdev->gpu_props.props.raw_props.shader_present;
		freqs[0] = nominal_freq;
	} else {
		kbase_devfreq_opp_translate(kbdev, nominal_freq, &core_mask,
					    freqs, volts);
	}

#if IS_ENABLED(CONFIG_REGULATOR)
	/* Regulators and clocks work in pairs: every clock has a regulator,
	 * and we never expect to have more regulators than clocks.
	 *
	 * We always need to increase the voltage before increasing
	 * the frequency of a regulator/clock pair, otherwise the clock
	 * wouldn't have enough power to perform the transition.
	 *
	 * It's always safer to decrease the frequency before decreasing
	 * voltage of a regulator/clock pair, otherwise the clock could have
	 * problems operating if it is deprived of the necessary power
	 * to sustain its current frequency (even if that happens for a short
	 * transition interval).
	 */
	for (i = 0; i < kbdev->nr_clocks; i++) {
		prev_freqs[i] = kbdev->current_freqs[i];
		if (kbdev->regulators[i] &&
				kbdev->current_voltages[i] != volts[i] &&
				(prev_freqs[i] ? prev_freqs[i] < freqs[i] :
				 kbdev->current_voltages[i] < volts[i])) {
			int err;

			err = regulator_set_voltage(kbdev->regulators[i],
				volts[i], volts[i]);
			if (!err) {
				kbdev->current_voltages[i] = volts[i];
			} else {
				dev_err(dev, "Failed to increase voltage (%d) (target %lu)\n",
					err, volts[i]);
				return err;
			}
		}
	}
#endif

	for (i = 0; i < kbdev->nr_clocks; i++) {
		if (kbdev->clocks[i] && kbdev->current_freqs[i] != freqs[i]) {
			int err;

			err = clk_set_rate(kbdev->clocks[i], freqs[i]);
			/* CCF may return success after a failed provider update.
			 * Confirm the exact MFG OPP before lowering voltage.
			 */
			if (!err && clk_get_rate(kbdev->clocks[i]) != freqs[i])
				err = -EIO;
			if (!err) {
				kbdev->current_freqs[i] = freqs[i];
			} else {
				/* A failed FHCTL hop can leave the old rate
				 * unconfirmed. Even a request for the old OPP
				 * must then go through the provider again.
				 */
				kbdev->current_freqs[i] = 0;
				dev_err(dev, "Failed to set clock %lu (target %lu)\n",
					freqs[i], *target_freq);
				return err;
			}
		}
	}

#if IS_ENABLED(CONFIG_REGULATOR)
	for (i = 0; i < kbdev->nr_clocks; i++) {
		if (kbdev->regulators[i] &&
				kbdev->current_voltages[i] != volts[i] &&
				(prev_freqs[i] > freqs[i] ||
				 ((!prev_freqs[i] || prev_freqs[i] == freqs[i]) &&
				  kbdev->current_voltages[i] > volts[i]))) {
			int err;

			err = regulator_set_voltage(kbdev->regulators[i],
				volts[i], volts[i]);
			if (!err) {
				kbdev->current_voltages[i] = volts[i];
			} else {
				dev_err(dev, "Failed to decrease voltage (%d) (target %lu)\n",
					err, volts[i]);
				return err;
			}
		}
	}
#endif

	if (core_mask != kbdev->current_core_mask)
		kbase_devfreq_set_core_mask(kbdev, core_mask);

	*target_freq = nominal_freq;
	kbdev->current_nominal_freq = nominal_freq;

	KBASE_TLSTREAM_AUX_DEVFREQ_TARGET(kbdev, (u64)nominal_freq);

	return 0;
}

void kbase_devfreq_force_freq(struct kbase_device *kbdev, unsigned long freq)
{
	unsigned long target_freq = freq;

	kbase_devfreq_target(kbdev->dev, &target_freq, 0);
}

static int
kbase_devfreq_cur_freq(struct device *dev, unsigned long *freq)
{
	struct kbase_device *kbdev = dev_get_drvdata(dev);

	*freq = kbdev->current_nominal_freq;

	return 0;
}

/* Only the ordered devfreq queue owns the policy reference and request.
 * The teardown path may release them after draining that queue.
 */
static void kbase_devfreq_put_little(struct kbase_devfreq_queue_info *info)
{
	if (info->little_policy) {
		freq_qos_remove_request(&info->little_min);
		cpufreq_cpu_put(info->little_policy);
		info->little_policy = NULL;
	}
}

static void kbase_devfreq_little_worker(struct work_struct *work)
{
	struct kbase_devfreq_queue_info *info = container_of(to_delayed_work(work),
			struct kbase_devfreq_queue_info, little_work);
	struct kbase_device *kbdev = container_of(info, struct kbase_device,
						  devfreq_queue);
	struct cpufreq_policy *policy = NULL;
	unsigned long flags, now;
	unsigned int cpu;
	bool active;

	spin_lock_irqsave(&kbdev->hwaccess_lock, flags);
	now = jiffies;
	active = info->workq && info->req_type != DEVFREQ_WORK_SUSPEND &&
		 info->little_until && time_before(now, info->little_until);
	if (active)
		queue_delayed_work(info->workq, &info->little_work,
				   info->little_until - now);
	else
		info->little_until = 0;
	spin_unlock_irqrestore(&kbdev->hwaccess_lock, flags);

	/* A continuous stream of frames must not pin a departing policy.
	 * Recheck its mapping once per expiry, outside both spinlocks.
	 */
	if (active) {
		for (cpu = 0; cpu < 4 && cpu < nr_cpu_ids; cpu++) {
			policy = cpufreq_cpu_get(cpu);
			if (policy)
				break;
		}
	}
	if (policy == info->little_policy) {
		if (policy)
			cpufreq_cpu_put(policy);
		return;
	}

	kbase_devfreq_put_little(info);
	if (!policy)
		return;
	if (freq_qos_add_request(&policy->constraints, &info->little_min,
				 FREQ_QOS_MIN, 750000) < 0)
		cpufreq_cpu_put(policy);
	else
		info->little_policy = policy;
}

/* At sustained peak load, CPU submission and completion latency can
 * consume the remaining frame budget. Only vote for the A55 cluster.
 * Refresh the deadline without moving the timer on every GPU sample.
 */
static void kbase_devfreq_feed_little(struct kbase_device *kbdev)
{
	struct kbase_devfreq_queue_info *info = &kbdev->devfreq_queue;
	unsigned long flags;

	spin_lock_irqsave(&kbdev->hwaccess_lock, flags);
	if (info->workq && info->req_type != DEVFREQ_WORK_SUSPEND) {
		/* Reserve zero for an inactive request, including at wrap. */
		info->little_until = (jiffies + msecs_to_jiffies(200)) ?: 1;
		if (!delayed_work_pending(&info->little_work))
			queue_delayed_work(info->workq, &info->little_work, 0);
	}
	spin_unlock_irqrestore(&kbdev->hwaccess_lock, flags);
}

static const struct devfreq_simple_ondemand_data chopin_ondemand = {
	.upthreshold = 54,
	.downdifferential = 13,
};

/*
 * Linux 6.18 reads the simple_ondemand settings after get_dev_status,
 * under the devfreq lock. At high utilization near peak, a short gap
 * between submissions used to drop 836 to 512 MHz in two polls and
 * delay subsequent frames. Protect at most two sparse samples. A real
 * idle window immediately lifts the hold. Leave the measured utilization
 * and the core's thermal and QoS resolution untouched.
 */
static bool kbase_devfreq_hysteresis(struct kbase_device *kbdev,
				     const struct devfreq_dev_status *stat,
				     bool graphics)
{
	struct devfreq_simple_ondemand_data cfg = chopin_ondemand;
	const unsigned int down = cfg.upthreshold - cfg.downdifferential;
	const unsigned int divisor = cfg.upthreshold - cfg.downdifferential / 2;
	u8 hold = kbdev->peak_hold;
	bool near_peak = stat->current_frequency >= 800000000;
	u64 busy = (u64)stat->busy_time * 100;
	u64 total = stat->total_time;
	/* OPP and QoS notifiers can sample back to back. Require at least
	 * 10 ms of JM metrics (256 ns per tick) before counting a window.
	 */
	bool high_opp = graphics && total >= 39063 &&
			stat->current_frequency >= 650000000;
	bool loaded = near_peak && total && busy >= total * 48;
	bool sustained = high_opp && loaded && hold == 2 && kbdev->high_load_polls;

	lockdep_assert_held(&kbdev->pm.backend.metrics.lock);

	if (!near_peak || !total || busy <= total * 15) {
		hold = 0;
	} else {
		if (hold) {
			cfg.upthreshold = 52;
			cfg.downdifferential = cfg.upthreshold - 15;
			hold--;
		}
		if (loaded)
			hold = 2;
	}

	/*
	 * Pace a sustained renderer through one short gap. At 90 fps,
	 * single samples below 600 MHz often rebound to 836 MHz on the
	 * next poll. The 6.18 proportional target is current MHz times
	 * utilization in percent divided by divisor. 593 MHz is the
	 * last OPP below 600. Do not extend a real idle or light window.
	 */
	if (high_opp && busy > total * down) {
		if (kbdev->high_load_polls < 2)
			kbdev->high_load_polls++;
	} else {
		if (high_opp && kbdev->high_load_polls == 2 &&
		    busy > total * 25 &&
		    busy * (stat->current_frequency / 1000000) <=
			    total * 593 * divisor)
			cfg.downdifferential = cfg.upthreshold - 15;
		kbdev->high_load_polls = 0;
	}

	kbdev->peak_hold = hold;
	kbdev->ondemand_cfg = cfg;
	return sustained;
}

static int
kbase_devfreq_status(struct device *dev, struct devfreq_dev_status *stat)
{
	struct kbase_device *kbdev = dev_get_drvdata(dev);
	struct kbasep_pm_metrics diff;
	unsigned long flags;
	bool graphics = false;
	bool sustained;

	/* Serialize both the cursor and its history with runtime resume. */
	spin_lock_irqsave(&kbdev->pm.backend.metrics.lock, flags);
	kbase_pm_get_dvfs_metrics_locked(kbdev, &kbdev->last_devfreq_metrics, &diff);

	stat->busy_time = diff.time_busy;
	stat->total_time = diff.time_busy + diff.time_idle;
	stat->current_frequency = kbdev->current_nominal_freq;
	stat->private_data = NULL;
#if !MALI_USE_CSF
	/* JM accounts graphics jobs from both GLES and Vulkan here. */
	graphics = diff.busy_gl != 0;
#endif
	sustained = kbase_devfreq_hysteresis(kbdev, stat, graphics);
	spin_unlock_irqrestore(&kbdev->pm.backend.metrics.lock, flags);

	if (sustained)
		kbase_devfreq_feed_little(kbdev);

#if MALI_USE_CSF && defined CONFIG_DEVFREQ_THERMAL
	kbase_ipa_reset_data(kbdev);
#endif

	return 0;
}

static int kbase_devfreq_init_freq_table(struct kbase_device *kbdev,
		struct devfreq_dev_profile *dp)
{
	int count;
	int i = 0;
	unsigned long freq;
	struct dev_pm_opp *opp;

#if KERNEL_VERSION(4, 11, 0) > LINUX_VERSION_CODE
	rcu_read_lock();
#endif
	count = dev_pm_opp_get_opp_count(kbdev->dev);
#if KERNEL_VERSION(4, 11, 0) > LINUX_VERSION_CODE
	rcu_read_unlock();
#endif
	if (count < 0)
		return count;

	dp->freq_table = kmalloc_array(count, sizeof(dp->freq_table[0]),
				GFP_KERNEL);
	if (!dp->freq_table)
		return -ENOMEM;

#if KERNEL_VERSION(4, 11, 0) > LINUX_VERSION_CODE
	rcu_read_lock();
#endif
	for (i = 0, freq = ULONG_MAX; i < count; i++, freq--) {
		opp = dev_pm_opp_find_freq_floor(kbdev->dev, &freq);
		if (IS_ERR(opp))
			break;
#if KERNEL_VERSION(4, 11, 0) <= LINUX_VERSION_CODE
		dev_pm_opp_put(opp);
#endif /* KERNEL_VERSION(4, 11, 0) <= LINUX_VERSION_CODE */

		dp->freq_table[i] = freq;
	}
#if KERNEL_VERSION(4, 11, 0) > LINUX_VERSION_CODE
	rcu_read_unlock();
#endif

	if (count != i)
		dev_warn(kbdev->dev, "Unable to enumerate all OPPs (%d!=%d\n",
				count, i);

	dp->max_state = i;

	/* Have the lowest clock as suspend clock.
	 * It may be overridden by 'opp-mali-errata-1485982'.
	 */
	if (kbdev->pm.backend.gpu_clock_slow_down_wa) {
		freq = 0;
		opp = dev_pm_opp_find_freq_ceil(kbdev->dev, &freq);
		if (IS_ERR(opp)) {
			dev_err(kbdev->dev, "failed to find slowest clock");
			return 0;
		}
		dev_info(kbdev->dev, "suspend clock %lu from slowest", freq);
		kbdev->pm.backend.gpu_clock_suspend_freq = freq;
	}

	return 0;
}

static void kbase_devfreq_term_freq_table(struct kbase_device *kbdev)
{
	struct devfreq_dev_profile *dp = &kbdev->devfreq_profile;

	kfree(dp->freq_table);
	dp->freq_table = NULL;
}

static void kbase_devfreq_term_core_mask_table(struct kbase_device *kbdev)
{
	kfree(kbdev->devfreq_table);
	kbdev->devfreq_table = NULL;
}

static void kbase_devfreq_exit(struct device *dev)
{
	struct kbase_device *kbdev = dev_get_drvdata(dev);

	if (kbdev)
		kbase_devfreq_term_freq_table(kbdev);
}

static void kbasep_devfreq_read_suspend_clock(struct kbase_device *kbdev,
		struct device_node *node)
{
	u64 freq = 0;
	int err = 0;

	/* Check if this node is the opp entry having 'opp-mali-errata-1485982'
	 * to get the suspend clock, otherwise skip it.
	 */
	if (!of_property_read_bool(node, "opp-mali-errata-1485982"))
		return;

	/* In kbase DevFreq, the clock will be read from 'opp-hz'
	 * and translated into the actual clock by opp_translate.
	 *
	 * In customer DVFS, the clock will be read from 'opp-hz-real'
	 * for clk driver. If 'opp-hz-real' does not exist,
	 * read from 'opp-hz'.
	 */
	if (IS_ENABLED(CONFIG_MALI_DEVFREQ))
		err = of_property_read_u64(node, "opp-hz", &freq);
	else {
		if (of_property_read_u64(node, "opp-hz-real", &freq))
			err = of_property_read_u64(node, "opp-hz", &freq);
	}

	if (WARN_ON(err || !freq))
		return;

	kbdev->pm.backend.gpu_clock_suspend_freq = freq;
	dev_info(kbdev->dev,
		"suspend clock %llu by opp-mali-errata-1485982", freq);
}

static int kbase_devfreq_init_core_mask_table(struct kbase_device *kbdev)
{
#ifndef CONFIG_OF
	/* OPP table initialization requires at least the capability to get
	 * regulators and clocks from the device tree, as well as parsing
	 * arrays of unsigned integer values.
	 *
	 * The whole initialization process shall simply be skipped if the
	 * minimum capability is not available.
	 */
	return 0;
#else
	struct device_node *opp_node = of_parse_phandle(kbdev->dev->of_node,
			"operating-points-v2", 0);
	struct device_node *node;
	int i = 0;
	int count;
	u64 shader_present = kbdev->gpu_props.props.raw_props.shader_present;

	if (!opp_node)
		return 0;
	if (!of_device_is_compatible(opp_node, "operating-points-v2-mali"))
		return 0;

	count = dev_pm_opp_get_opp_count(kbdev->dev);
	kbdev->devfreq_table = kmalloc_array(count,
			sizeof(struct kbase_devfreq_opp), GFP_KERNEL);
	if (!kbdev->devfreq_table)
		return -ENOMEM;

	for_each_available_child_of_node(opp_node, node) {
		const void *core_count_p;
		u64 core_mask, opp_freq,
			real_freqs[BASE_MAX_NR_CLOCKS_REGULATORS];
		int err;
#if IS_ENABLED(CONFIG_REGULATOR)
		u32 opp_volts[BASE_MAX_NR_CLOCKS_REGULATORS];
#endif

		/* Read suspend clock from opp table */
		if (kbdev->pm.backend.gpu_clock_slow_down_wa)
			kbasep_devfreq_read_suspend_clock(kbdev, node);

		err = of_property_read_u64(node, "opp-hz", &opp_freq);
		if (err) {
			dev_warn(kbdev->dev, "Failed to read opp-hz property with error %d\n",
					err);
			continue;
		}


#if BASE_MAX_NR_CLOCKS_REGULATORS > 1
		err = of_property_read_u64_array(node, "opp-hz-real",
				real_freqs, kbdev->nr_clocks);
#else
		WARN_ON(kbdev->nr_clocks != 1);
		err = of_property_read_u64(node, "opp-hz-real", real_freqs);
#endif
		if (err < 0) {
			dev_warn(kbdev->dev, "Failed to read opp-hz-real property with error %d\n",
					err);
			continue;
		}
#if IS_ENABLED(CONFIG_REGULATOR)
		err = of_property_read_u32_array(node,
			"opp-microvolt", opp_volts, kbdev->nr_regulators);
		if (err < 0) {
			dev_warn(kbdev->dev, "Failed to read opp-microvolt property with error %d\n",
					err);
			continue;
		}
#endif

		if (of_property_read_u64(node, "opp-core-mask", &core_mask))
			core_mask = shader_present;
		if (core_mask != shader_present && corestack_driver_control) {

			dev_warn(kbdev->dev, "Ignoring OPP %llu - Dynamic Core Scaling not supported on this GPU\n",
					opp_freq);
			continue;
		}

		core_count_p = of_get_property(node, "opp-core-count", NULL);
		if (core_count_p) {
			u64 remaining_core_mask =
				kbdev->gpu_props.props.raw_props.shader_present;
			int core_count = be32_to_cpup(core_count_p);

			core_mask = 0;

			for (; core_count > 0; core_count--) {
				int core = ffs(remaining_core_mask);

				if (!core) {
					dev_err(kbdev->dev, "OPP has more cores than GPU\n");
					return -ENODEV;
				}

				core_mask |= (1ull << (core-1));
				remaining_core_mask &= ~(1ull << (core-1));
			}
		}

		if (!core_mask) {
			dev_err(kbdev->dev, "OPP has invalid core mask of 0\n");
			return -ENODEV;
		}

		kbdev->devfreq_table[i].opp_freq = opp_freq;
		kbdev->devfreq_table[i].core_mask = core_mask;
		if (kbdev->nr_clocks > 0) {
			int j;

			for (j = 0; j < kbdev->nr_clocks; j++)
				kbdev->devfreq_table[i].real_freqs[j] =
					real_freqs[j];
		}
#if IS_ENABLED(CONFIG_REGULATOR)
		if (kbdev->nr_regulators > 0) {
			int j;

			for (j = 0; j < kbdev->nr_regulators; j++)
				kbdev->devfreq_table[i].opp_volts[j] =
						opp_volts[j];
		}
#endif

		dev_info(kbdev->dev, "OPP %d : opp_freq=%llu core_mask=%llx\n",
				i, opp_freq, core_mask);

		i++;
	}

	kbdev->num_opps = i;

	return 0;
#endif /* CONFIG_OF */
}

static const char *kbase_devfreq_req_type_name(enum kbase_devfreq_work_type type)
{
	const char *p;

	switch (type) {
	case DEVFREQ_WORK_NONE:
		p = "devfreq_none";
		break;
	case DEVFREQ_WORK_SUSPEND:
		p = "devfreq_suspend";
		break;
	case DEVFREQ_WORK_RESUME:
		p = "devfreq_resume";
		break;
	default:
		p = "Unknown devfreq_type";
	}
	return p;
}

static void kbase_devfreq_suspend_resume_worker(struct work_struct *work)
{
	struct kbase_devfreq_queue_info *info = container_of(work,
			struct kbase_devfreq_queue_info, work);
	struct kbase_device *kbdev = container_of(info, struct kbase_device,
			devfreq_queue);
	unsigned long flags;
	enum kbase_devfreq_work_type type, acted_type;

	spin_lock_irqsave(&kbdev->hwaccess_lock, flags);
	type = kbdev->devfreq_queue.req_type;
	spin_unlock_irqrestore(&kbdev->hwaccess_lock, flags);

	acted_type = kbdev->devfreq_queue.acted_type;
	dev_dbg(kbdev->dev, "Worker handles queued req: %s (acted: %s)\n",
		kbase_devfreq_req_type_name(type),
		kbase_devfreq_req_type_name(acted_type));
	switch (type) {
	case DEVFREQ_WORK_SUSPEND:
	case DEVFREQ_WORK_RESUME:
		if (type != acted_type) {
			if (type == DEVFREQ_WORK_RESUME)
				devfreq_resume_device(kbdev->devfreq);
			else
				devfreq_suspend_device(kbdev->devfreq);
			dev_dbg(kbdev->dev, "Devfreq transition occured: %s => %s\n",
				kbase_devfreq_req_type_name(acted_type),
				kbase_devfreq_req_type_name(type));
			kbdev->devfreq_queue.acted_type = type;
		}
		break;
	default:
		WARN_ON(1);
	}
}

void kbase_devfreq_enqueue_work(struct kbase_device *kbdev,
				       enum kbase_devfreq_work_type work_type)
{
	struct kbase_devfreq_queue_info *info = &kbdev->devfreq_queue;
	unsigned long flags;

	WARN_ON(work_type == DEVFREQ_WORK_NONE);
	spin_lock_irqsave(&kbdev->hwaccess_lock, flags);
	/* Skip enqueuing a work if workqueue has already been terminated. */
	if (likely(info->workq)) {
		info->req_type = work_type;
		/* A queue flush does not include a future timer. Expire the
		 * vote immediately, even if a resume coalesces with suspend.
		 */
		if (work_type == DEVFREQ_WORK_SUSPEND && info->little_until) {
			info->little_until = 0;
			mod_delayed_work(info->workq, &info->little_work, 0);
		}
		queue_work(info->workq, &info->work);
	}
	spin_unlock_irqrestore(&kbdev->hwaccess_lock, flags);
	dev_dbg(kbdev->dev, "Enqueuing devfreq req: %s\n",
		kbase_devfreq_req_type_name(work_type));
}

static int kbase_devfreq_work_init(struct kbase_device *kbdev)
{
	struct kbase_devfreq_queue_info *info = &kbdev->devfreq_queue;
	struct workqueue_struct *workq;
	unsigned long flags;

	workq = alloc_ordered_workqueue("devfreq_workq", 0);
	if (!workq)
		return -ENOMEM;

	INIT_WORK(&info->work, kbase_devfreq_suspend_resume_worker);
	INIT_DELAYED_WORK(&info->little_work, kbase_devfreq_little_worker);
	spin_lock_irqsave(&kbdev->hwaccess_lock, flags);
	info->req_type = DEVFREQ_WORK_NONE;
	info->acted_type = DEVFREQ_WORK_RESUME;
	info->little_until = 0;
	info->workq = workq;
	spin_unlock_irqrestore(&kbdev->hwaccess_lock, flags);
	return 0;
}

static void kbase_devfreq_work_term(struct kbase_device *kbdev)
{
	unsigned long flags;
	struct workqueue_struct *workq;

	spin_lock_irqsave(&kbdev->hwaccess_lock, flags);
	workq = kbdev->devfreq_queue.workq;
	kbdev->devfreq_queue.workq = NULL;
	spin_unlock_irqrestore(&kbdev->hwaccess_lock, flags);

	cancel_delayed_work_sync(&kbdev->devfreq_queue.little_work);
	destroy_workqueue(workq);
	kbase_devfreq_put_little(&kbdev->devfreq_queue);
}


int kbase_devfreq_init(struct kbase_device *kbdev)
{
	struct devfreq_dev_profile *dp;
	int err;
	unsigned int i;

	if (kbdev->nr_clocks == 0) {
		dev_err(kbdev->dev, "Clock not available for devfreq\n");
		return -ENODEV;
	}

	for (i = 0; i < kbdev->nr_clocks; i++) {
		if (kbdev->clocks[i])
			kbdev->current_freqs[i] =
				clk_get_rate(kbdev->clocks[i]);
		else
			kbdev->current_freqs[i] = 0;
	}
	kbdev->current_nominal_freq = kbdev->current_freqs[0];
	/* PM initialized core availability before devfreq can publish ->target. */
	kbdev->current_core_mask = kbdev->pm.backend.ca_cores_enabled;

	dp = &kbdev->devfreq_profile;

	dp->initial_freq = kbdev->current_freqs[0];
	dp->polling_ms = 25;
	dp->target = kbase_devfreq_target;
	dp->get_dev_status = kbase_devfreq_status;
	dp->get_cur_freq = kbase_devfreq_cur_freq;
	dp->exit = kbase_devfreq_exit;

	if (kbase_devfreq_init_freq_table(kbdev, dp))
		return -EFAULT;

	if (dp->max_state > 0) {
		/* Record the maximum frequency possible */
		kbdev->gpu_props.props.core_props.gpu_freq_khz_max =
			dp->freq_table[0] / 1000;
	}

	err = kbase_devfreq_init_core_mask_table(kbdev);
	if (err) {
		kbase_devfreq_term_freq_table(kbdev);
		return err;
	}

	kbdev->ondemand_cfg = chopin_ondemand;
	kbdev->devfreq = devfreq_add_device(kbdev->dev, dp, "simple_ondemand",
					   &kbdev->ondemand_cfg);
	if (IS_ERR(kbdev->devfreq)) {
		err = PTR_ERR(kbdev->devfreq);
		kbdev->devfreq = NULL;
		kbase_devfreq_term_core_mask_table(kbdev);
		kbase_devfreq_term_freq_table(kbdev);
		dev_err(kbdev->dev, "Fail to add devfreq device(%d)\n", err);
		return err;
	}

	/* Initialize devfreq suspend/resume workqueue */
	err = kbase_devfreq_work_init(kbdev);
	if (err) {
		if (devfreq_remove_device(kbdev->devfreq))
			dev_err(kbdev->dev, "Fail to rm devfreq\n");
		kbdev->devfreq = NULL;
		kbase_devfreq_term_core_mask_table(kbdev);
		dev_err(kbdev->dev, "Fail to init devfreq workqueue\n");
		return err;
	}

	/* devfreq_add_device only copies a few of kbdev->dev's fields, so
	 * set drvdata explicitly so IPA models can access kbdev.
	 */
	dev_set_drvdata(&kbdev->devfreq->dev, kbdev);

	err = devfreq_register_opp_notifier(kbdev->dev, kbdev->devfreq);
	if (err) {
		dev_err(kbdev->dev,
			"Failed to register OPP notifier (%d)\n", err);
		goto opp_notifier_failed;
	}

#if IS_ENABLED(CONFIG_DEVFREQ_THERMAL)
	err = kbase_ipa_init(kbdev);
	if (err) {
		dev_err(kbdev->dev, "IPA initialization failed\n");
		goto ipa_init_failed;
	}

	kbdev->devfreq_cooling = of_devfreq_cooling_register_power(
			kbdev->dev->of_node,
			kbdev->devfreq,
			&kbase_ipa_power_model_ops);
	if (IS_ERR_OR_NULL(kbdev->devfreq_cooling)) {
		err = PTR_ERR(kbdev->devfreq_cooling);
		dev_err(kbdev->dev,
			"Failed to register cooling device (%d)\n",
			err);
		goto cooling_reg_failed;
	}
#endif

	return 0;

#if IS_ENABLED(CONFIG_DEVFREQ_THERMAL)
cooling_reg_failed:
	kbase_ipa_term(kbdev);
ipa_init_failed:
	devfreq_unregister_opp_notifier(kbdev->dev, kbdev->devfreq);
#endif /* CONFIG_DEVFREQ_THERMAL */

opp_notifier_failed:
	kbase_devfreq_work_term(kbdev);

	if (devfreq_remove_device(kbdev->devfreq))
		dev_err(kbdev->dev, "Failed to terminate devfreq (%d)\n", err);

	kbdev->devfreq = NULL;

	kbase_devfreq_term_core_mask_table(kbdev);

	return err;
}

void kbase_devfreq_term(struct kbase_device *kbdev)
{
	int err;

	dev_dbg(kbdev->dev, "Term Mali devfreq\n");

#if IS_ENABLED(CONFIG_DEVFREQ_THERMAL)
	if (kbdev->devfreq_cooling)
		devfreq_cooling_unregister(kbdev->devfreq_cooling);

	kbase_ipa_term(kbdev);
#endif

	devfreq_unregister_opp_notifier(kbdev->dev, kbdev->devfreq);

	kbase_devfreq_work_term(kbdev);

	err = devfreq_remove_device(kbdev->devfreq);
	if (err)
		dev_err(kbdev->dev, "Failed to terminate devfreq (%d)\n", err);
	else
		kbdev->devfreq = NULL;

	kbase_devfreq_term_core_mask_table(kbdev);
}
