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
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>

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
static bool activated, stopping, vm_held;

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

	s->limit = 0;
	for (i = 0; i < ARRAY_SIZE(host_zones); i++) {
		struct thermal_zone_device *tz = thermal_zone_get_zone_by_name(host_zones[i]);

		if (IS_ERR(tz))
			continue;
		rc = thermal_zone_get_temp(tz, &val);
		if (!retried && (rc == -EAGAIN || rc == -ETIMEDOUT || rc == -ENODATA)) {
			retried = true;
			usleep_range(1000, 1500);
			rc = thermal_zone_get_temp(tz, &val);
		}
		if (rc || val <= 0)
			continue;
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
	/* Pure non-rebooting telemetry aligned with stock 4.14: never trigger
	 * forced reboots for low battery, thermal thresholds, missing samples,
	 * or boot timers. Hardware LVTS critical trips & Android ThermalHAL
	 * own thermal policy just like stock 4.14.
	 */
	if (!ret) {
		last_sample = s;
		last_sample_s = now;
		sample_count++;
		cell_max = max(cell_max, s.cell);
		chip_max = max(chip_max, s.peak);
	}
	queue_delayed_work(system_freezable_wq, &host_poll, 5 * HZ);
	mutex_unlock(&host_lock);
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
	if (!capable(CAP_SYS_BOOT))
		return -EPERM;
	guard(mutex)(&host_lock);
	if (sysfs_streq(buf, "vm-release")) {
		if (vm_held)
			__pm_relax(host_wake);
		vm_held = false;
		return count;
	}
	if (sysfs_streq(buf, "vm-hold")) {
		if (!vm_held)
			__pm_stay_awake(host_wake);
		vm_held = true;
		return count;
	}
	if (sysfs_streq(buf, "activate")) {
		activated = true;
		return count;
	}
	return -EINVAL;
}

static struct kobj_attribute host_attr = __ATTR(chopin_session, 0600, host_show, host_store);

static int __init host_init(void)
{
	int ret;

	if (!of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-vm-session"))
		return 0;
	BUILD_BUG_ON(ARRAY_SIZE(host_zones) != 17);
	activated = true;
	host_wake = wakeup_source_register(NULL, "chopin-vm-host");
	ret = host_wake ? sysfs_create_file(firmware_kobj, &host_attr.attr) : -ENOMEM;
	if (ret)
		pr_err("chopin host telemetry unavailable: %d\n", ret);
	queue_delayed_work(system_freezable_wq, &host_poll, 5 * HZ);
	return 0;
}
late_initcall(host_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin monitored virtual machine host");
