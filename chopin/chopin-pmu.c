// SPDX-License-Identifier: GPL-2.0-only
// MT6360 observer for K10A, with an opt-in, low-current torch on FLED1.
// The charger, TCPC, regulators and flash strobe settings are read-only.
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/leds.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/workqueue.h>

#define PMU_INFO	0x00
#define CHG_CTRL1	0x11
#define CHG_CTRL2	0x12
#define CHG_CTRL3	0x13
#define CHG_CTRL4	0x14
#define CHG_CTRL7	0x17
#define USB_STATUS	0x27
#define CHG_STAT	0x4a
#define FLEDEN		0x7e
#define FOD_STAT	0xe7
#define FLEDSTAT1	0xe9
#define CHGSTAT2	0xe1
#define FLED1_CURRENT	0x75
#define TORCH1_ON	(BIT(3) | BIT(1))
#define TORCH_DEADLINE	(60 * HZ)

struct k10a_torch {
	struct i2c_client *client;
	struct led_classdev led;
	struct delayed_work guard;
	struct mutex lock;
	unsigned long until;
	u8 level, original;
	bool owns_current, owns_light, must_off, closed;
};

static bool torch_allowed(struct k10a_torch *t)
{
	struct power_supply *psy = power_supply_get_by_name("battery");
	union power_supply_propval temp, capacity;
	int status, input;
	bool good;

	if (!psy)
		return false;
	good = !power_supply_get_property(psy, POWER_SUPPLY_PROP_TEMP, &temp) &&
		!power_supply_get_property(psy, POWER_SUPPLY_PROP_CAPACITY, &capacity) &&
		temp.intval > 0 && temp.intval < 420 && capacity.intval > 15 &&
		capacity.intval <= 100;
	power_supply_put(psy);
	if (!good)
		return false;
	status = i2c_smbus_read_byte_data(t->client, FLEDSTAT1);
	input = i2c_smbus_read_byte_data(t->client, CHGSTAT2);
	return status >= 0 && input >= 0 && !(status & (BIT(7) | BIT(6) | BIT(3))) &&
		!(input & BIT(3));
}

/* Never touch the other channel, the strobe bit or unrelated PMU fields. */
static int torch_update(struct i2c_client *client, u8 reg, u8 value)
{
	int ret;

	if (reg != FLED1_CURRENT && reg != FLEDEN)
		return -EINVAL;
	ret = i2c_smbus_write_byte_data(client, reg, value);
	if (ret)
		return ret;
	ret = i2c_smbus_read_byte_data(client, reg);
	return ret == value ? 0 : ret < 0 ? ret : -EIO;
}

static int torch_off(struct k10a_torch *t)
{
	int i, ret = 0;

	if (t->owns_light) {
		t->must_off = true;
		for (i = 0; i < 3; ++i) {
			int state = i2c_smbus_read_byte_data(t->client, FLEDEN);

			if (state >= 0 && !(state & TORCH1_ON)) {
				ret = 0;
				break;
			}
			ret = state < 0 ? state :
				torch_update(t->client, FLEDEN, state & ~TORCH1_ON);
			if (!ret)
				break;
			usleep_range(1000, 2000);
		}
		if (ret) {
			dev_err_ratelimited(&t->client->dev, "torch off not confirmed: %d\n", ret);
			if (!t->closed)
				mod_delayed_work(system_wq, &t->guard, msecs_to_jiffies(100));
			return ret;
		}
		t->owns_light = false;
		t->must_off = false;
	}
	WRITE_ONCE(t->level, 0);
	if (t->owns_current) {
		ret = torch_update(t->client, FLED1_CURRENT, t->original);
		if (!ret)
			t->owns_current = false;
	}
	return ret;
}

static void torch_guard(struct work_struct *work)
{
	struct k10a_torch *t = container_of(to_delayed_work(work), struct k10a_torch, guard);

	guard(mutex)(&t->lock);
	if (t->closed || !t->owns_light)
		return;
	if (t->must_off || !t->level || time_after_eq(jiffies, t->until) || !torch_allowed(t))
		torch_off(t);
	else
		mod_delayed_work(system_wq, &t->guard, HZ);
}

static int torch_set(struct led_classdev *led, enum led_brightness level)
{
	struct k10a_torch *t = container_of(led, struct k10a_torch, led);
	struct i2c_client *c = t->client;
	int ctl, current_reg, ret;

	guard(mutex)(&t->lock);
	if (level == LED_OFF)
		return torch_off(t);
	if (t->closed || t->must_off || level > 2)
		return -EINVAL;
	if (i2c_smbus_read_byte_data(c, PMU_INFO) != 0x53 || !torch_allowed(t)) {
		torch_off(t);
		return -EAGAIN;
	}
	ctl = i2c_smbus_read_byte_data(c, FLEDEN);
	if (ctl < 0 || (ctl & 15) != (t->owns_light ? TORCH1_ON : 0))
		return -EBUSY;
	current_reg = i2c_smbus_read_byte_data(c, FLED1_CURRENT);
	if (current_reg < 0)
		return current_reg;
	if (!t->owns_current) {
		t->original = current_reg;
		t->owns_current = true;
	}
	/* 25 or 37.5 mA, never above the board's factory torch current. */
	ret = torch_update(c, FLED1_CURRENT, (current_reg & 0xe0) | (level - 1));
	if (ret)
		goto failed;
	if (!t->owns_light) {
		t->until = jiffies + TORCH_DEADLINE;
		t->owns_light = true;
		mod_delayed_work(system_wq, &t->guard, HZ);
		ret = torch_update(c, FLEDEN, ctl | TORCH1_ON);
		if (ret)
			goto failed;
	}
	WRITE_ONCE(t->level, level);
	return 0;
failed:
	torch_off(t);
	return ret;
}

static enum led_brightness torch_get(struct led_classdev *led)
{
	struct k10a_torch *t = container_of(led, struct k10a_torch, led);

	return READ_ONCE(t->level);
}

static void torch_quiesce(void *data)
{
	struct k10a_torch *t = data;

	mutex_lock(&t->lock);
	t->closed = true;
	torch_off(t);
	mutex_unlock(&t->lock);
	cancel_delayed_work_sync(&t->guard);
}

static ssize_t power_snapshot_show(struct device *dev, struct device_attribute *attr,
				   char *buf)
{
	struct i2c_client *client = to_i2c_client(dev);
	static const u8 regs[] = {
		PMU_INFO, FOD_STAT, USB_STATUS, CHG_STAT, CHG_CTRL1, CHG_CTRL2,
		CHG_CTRL3, CHG_CTRL4, CHG_CTRL7, FLEDEN, FLEDSTAT1, FOD_STAT,
	};
	static const char * const states[] = { "idle", "charging", "done", "fault" };
	u8 sample[ARRAY_SIZE(regs)];
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(regs); ++i) {
		ret = i2c_smbus_read_byte_data(client, regs[i]);
		if (ret < 0)
			return ret;
		if (!i && (ret & 0xf0) != 0x50)
			return -ENODEV;
		sample[i] = ret;
	}
	if ((sample[1] ^ sample[11]) & BIT(4))
		return -EAGAIN;
	/* Limit selectors describe configuration, not current flowing into the cell. */
	return sysfs_emit(buf, "rev=%u input=%u port=%u state=%s sleep=%u limit_source=%u "
			  "aicr_ma=%u cv_mv=%u ichg_ma=%u fled_en=%02x fled_status=%02x\n",
			  sample[0] & 15, !!(sample[1] & BIT(4)), (sample[2] >> 4) & 7,
			  states[sample[3] >> 6], !!(sample[4] & BIT(3)), (sample[5] >> 2) & 3,
			  100 + 50 * (sample[6] >> 2), 3900 + 10 * (sample[7] >> 1),
			  100 + 100 * (sample[8] >> 2), sample[9], sample[10]);
}
static DEVICE_ATTR_ADMIN_RO(power_snapshot);
static struct attribute *pmu_attrs[] = { &dev_attr_power_snapshot.attr, NULL };
ATTRIBUTE_GROUPS(pmu);

static int pmu_probe(struct i2c_client *client)
{
	struct k10a_torch *t;
	int ret;

	if (client->addr != 0x34 ||
	    !i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_READ_BYTE_DATA))
		return -ENODEV;
	if (!of_property_read_bool(client->dev.of_node, "xiaomi,k10a-low-torch"))
		return 0;
	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_BYTE_DATA) ||
	    i2c_smbus_read_byte_data(client, PMU_INFO) != 0x53)
		return -ENODEV;
	t = devm_kzalloc(&client->dev, sizeof(*t), GFP_KERNEL);
	if (!t)
		return -ENOMEM;
	mutex_init(&t->lock);
	INIT_DELAYED_WORK(&t->guard, torch_guard);
	t->client = client;
	i2c_set_clientdata(client, t);
	t->led.name = "chopin:torch";
	t->led.max_brightness = 2;
	t->led.brightness_set_blocking = torch_set;
	t->led.brightness_get = torch_get;
	ret = devm_add_action_or_reset(&client->dev, torch_quiesce, t);
	if (ret)
		return ret;
	return devm_led_classdev_register(&client->dev, &t->led);
}

static void pmu_shutdown(struct i2c_client *client)
{
	struct k10a_torch *t = i2c_get_clientdata(client);

	if (t)
		torch_quiesce(t);
}

static const struct of_device_id pmu_ids[] = {
	{ .compatible = "xiaomi,chopin-mt6360-observe" },
	{}
};
MODULE_DEVICE_TABLE(of, pmu_ids);
static struct i2c_driver pmu_driver = {
	.driver = {
		.name = "chopin-pmu",
		.of_match_table = pmu_ids,
		.dev_groups = pmu_groups,
		.suppress_bind_attrs = true,
	},
	.probe = pmu_probe,
	.shutdown = pmu_shutdown,
};
module_i2c_driver(pmu_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("K10A MT6360 status and bounded torch");
