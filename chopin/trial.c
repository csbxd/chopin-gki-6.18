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

// Report only the wait points of selected Android services. No user buffers.
#include <linux/sched/signal.h>
#include <linux/string.h>

static void report_stage(struct work_struct *work);
static DECLARE_DELAYED_WORK(stage_check, report_stage);

static void report_stage(struct work_struct *work)
{
	struct task_struct *p;
	unsigned int count = 0;
	static unsigned int round;

	rcu_read_lock();
	for_each_process(p) {
		char name[TASK_COMM_LEN];
		unsigned long wait;

		get_task_comm(name, p);
		if (strcmp(name, "init") && strcmp(name, "vold") &&
		    strcmp(name, "keystore2") && strcmp(name, "tee-supplicant") &&
		    strcmp(name, "android.hardwar") && strcmp(name, "zygote64") &&
		    strcmp(name, "adbd") && strcmp(name, "surfaceflinger") &&
		    strcmp(name, "system_server"))
			continue;
		wait = get_wchan(p);
		pr_info("chopin-trial: %s pid=%d state=%c wait=%ps\n", name,
			task_pid_nr(p), task_state_to_char(p), (void *)wait);
		if (++count >= 24)
			break;
	}
	rcu_read_unlock();
	if (++round < 5)
		schedule_delayed_work(&stage_check, 9 * HZ);
}

static int __init chopin_stage_init(void)
{
	schedule_delayed_work(&stage_check, 17 * HZ);
	return 0;
}
late_initcall(chopin_stage_init);
