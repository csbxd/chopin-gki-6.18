// SPDX-License-Identifier: GPL-2.0-only
/* Optional awake KVM host on the measured chopin board. All protection
 * decisions stay on the phone, even after the USB connection goes away.
 */
#include <linux/capability.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/delay.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/reboot.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>

#define SESSION_BOOT_LIMIT 150
#define SESSION_MIN_LEVEL 10
/* Match stock 4.14 mtktsbattery-sysrst (60.0 C) by default; when built with
 * CHOPIN_UNSAFE_NO_THERMAL_LIMIT=1, software thermal limits are disabled.
 */
#ifdef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
#define SESSION_CELL_LIMIT 0
#else
#define SESSION_CELL_LIMIT 600
#endif

static const char * const host_zones[] = {
	"lvts-vpu0", "lvts-vpu1", "lvts-gpu0", "lvts-gpu1", "lvts-infra",
	"lvts-cam", "lvts-md0", "lvts-md1", "lvts-md2",
	"lvts-big0", "lvts-big1", "lvts-big2", "lvts-big3",
	"lvts-little0", "lvts-little1", "lvts-little2", "lvts-little3",
};

struct host_sample {
	int peak, cell, limit, level;
};

static DEFINE_MUTEX(host_lock);
static struct wakeup_source *host_wake;
static struct host_sample last_sample;
static unsigned int sample_count;
static int chip_max, cell_max;
static u64 last_sample_s;
static bool activated, stopping;

static int host_supply(struct power_supply *s, enum power_supply_property p)
{
	union power_supply_propval value;

	if (!s || power_supply_get_property(s, p, &value))
		return -ENODATA;
	return value.intval;
}

static int host_read(struct host_sample *s)
{
	struct power_supply *battery;
	int i, val, rc;
	bool retried = false;

	battery = power_supply_get_by_name("battery");
	if (!battery)
		return -ENODEV;
	s->cell = host_supply(battery, POWER_SUPPLY_PROP_TEMP);
	s->level = host_supply(battery, POWER_SUPPLY_PROP_CAPACITY);
	power_supply_put(battery);
	if (s->cell <= 0 || s->level < 0 || s->level > 100)
		return -ENODATA;

	s->limit = SESSION_CELL_LIMIT;
#ifndef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
	if (s->cell >= s->limit || s->level <= SESSION_MIN_LEVEL)
		return -ERANGE;
#endif
	for (i = 0; i < ARRAY_SIZE(host_zones); i++) {
		struct thermal_zone_device *tz = thermal_zone_get_zone_by_name(host_zones[i]);

		if (IS_ERR(tz)) {
			pr_err_ratelimited("chopin guard lookup %s: %ld\n",
					   host_zones[i], PTR_ERR(tz));
#ifdef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
			continue;
#else
			return -ENODATA;
#endif
		}
		/* The MT6893 LVTS driver polls the measurement-valid bit for
		 * 4 ms. Only a transient read error may get one fresh conversion
		 * per complete sweep. Never use the previous sample or retry a
		 * real overtemperature, a missing device, or a suspect value.
		 */
		rc = thermal_zone_get_temp(tz, &val);
		if (!retried && (rc == -EAGAIN || rc == -ETIMEDOUT || rc == -ENODATA)) {
			retried = true;
			usleep_range(1000, 1500);
			rc = thermal_zone_get_temp(tz, &val);
			if (!rc && val > 0)
				pr_info_ratelimited("chopin guard fresh conversion %s: %d\n",
						    host_zones[i], val);
		}
		if (rc || val <= 0) {
			pr_err_ratelimited("chopin guard invalid %s: rc=%d value=%d\n",
					   host_zones[i], rc, rc ? 0 : val);
#ifdef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
			continue;
#else
			return -ENODATA;
#endif
		}
		/* The thermal core owns the device-tree critical trips. A valid
		 * hot sample is telemetry, not a request to reboot this slot.
		 */
		s->peak = max(s->peak, val);
	}
	return 0;
}

static void host_watch(struct work_struct *work);
static DECLARE_DELAYED_WORK(host_poll, host_watch);

static void host_watch(struct work_struct *work)
{
	struct host_sample s = {};
	u64 now = ktime_get_boottime_seconds();
	int ret;

	if (system_state > SYSTEM_RUNNING)
		return;
	ret = host_read(&s);
	mutex_lock(&host_lock);
	/* Allow platform drivers to finish probing only at first boot. */
	if ((ret && (ret == -ERANGE || sample_count || now >= 30)) ||
	    (!activated && now >= SESSION_BOOT_LIMIT)) {
		stopping = true;
		mutex_unlock(&host_lock);
		pr_err("chopin host stopping: sensors=%d peak=%d cell=%d level=%d active=%d\n",
		       ret, s.peak, s.cell, s.level, activated);
		__hw_protection_trigger("chopin host guard", 10000, HWPROT_ACT_REBOOT);
		return;
	}
	if (!ret) {
		last_sample = s;
		last_sample_s = now;
		sample_count++;
		cell_max = max(cell_max, s.cell);
		chip_max = max(chip_max, s.peak);
	}
	mutex_unlock(&host_lock);
	queue_delayed_work(system_freezable_wq, &host_poll, HZ);
}

static ssize_t host_show(struct kobject *k, struct kobj_attribute *attr, char *buf)
{
	guard(mutex)(&host_lock);
	return sysfs_emit(buf, "active=%u stopping=%u samples=%u last=%llu zones=%zu peak=%d cell=%d limit=%d level=%d max_chip=%d max_cell=%d\n",
			  activated, stopping, sample_count, last_sample_s, ARRAY_SIZE(host_zones),
			  last_sample.peak, last_sample.cell, last_sample.limit, last_sample.level,
			  chip_max, cell_max);
}

static ssize_t host_store(struct kobject *k, struct kobj_attribute *attr,
			  const char *buf, size_t count)
{
	u64 now = ktime_get_boottime_seconds();

	if (!capable(CAP_SYS_BOOT) || !sysfs_streq(buf, "activate"))
		return -EPERM;
	guard(mutex)(&host_lock);
	if (activated || stopping || sample_count < 10 || now >= SESSION_BOOT_LIMIT ||
	    now > last_sample_s + 2)
		return -EAGAIN;
	/* Host mode deliberately keeps the CPUs available for virtual machines.
	 * Screen power management is independent of this wakeup source.
	 */
	__pm_stay_awake(host_wake);
	activated = true;
	pr_info("chopin host active, on-device monitoring retained\n");
	return count;
}

static struct kobj_attribute host_attr = __ATTR(chopin_session, 0600, host_show, host_store);

static int __init host_init(void)
{
	const char *bootargs = NULL;
	int ret;

	if (!of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-vm-session"))
		return 0;
	BUILD_BUG_ON(ARRAY_SIZE(host_zones) != 17);
	if (of_chosen && !of_property_read_string(of_chosen, "bootargs", &bootargs) &&
	    bootargs && !strstr(bootargs, "androidboot.force_normal_boot=1")) {
		activated = true;
		pr_info("chopin host: recovery mode detected, skipping 150s boot timer (thermal guard active)\n");
	}
	host_wake = wakeup_source_register(NULL, "chopin-vm-host");
	ret = host_wake ? sysfs_create_file(firmware_kobj, &host_attr.attr) : -ENOMEM;
	if (ret)
		pr_err("chopin host unavailable: %d, will return to control\n", ret);
	queue_delayed_work(system_freezable_wq, &host_poll, HZ);
	return 0;
}
late_initcall(host_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin monitored virtual machine host");
