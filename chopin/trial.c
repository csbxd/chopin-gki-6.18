// SPDX-License-Identifier: GPL-2.0-only
// An opt-in lab kernel. Never include in a persistent or release configuration.
#include <linux/init.h>
#include <linux/reboot.h>
#include <linux/workqueue.h>
#include <linux/jiffies.h>
#include <linux/printk.h>

static void chopin_trial_end(struct work_struct *work)
{
	pr_notice("chopin: Android lab trial finished, restarting\n");
	kernel_restart(NULL);
}

static DECLARE_DELAYED_WORK(trial_timeout, chopin_trial_end);

static int __init chopin_trial_begin(void)
{
	pr_notice("chopin: single Android lab boot, 60s timeout\n");
	schedule_delayed_work(&trial_timeout, 60 * HZ);
	return 0;
}
late_initcall(chopin_trial_begin);
