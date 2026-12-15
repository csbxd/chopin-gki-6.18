// SPDX-License-Identifier: GPL-2.0-only
// MT6360 observer for K10A, with an opt-in, low-current torch on FLED1
// and a camera /dev/flashlight interface sharing the same thermal/battery guard.
// The charger, TCPC, regulators and high-current flash strobe remain read-only.
#include <linux/capability.h>
#include <linux/cred.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/ioctl.h>
#include <linux/leds.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/uaccess.h>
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

/* MTK flashlight v2 user ABI */
#define FL_MAGIC			'S'
#define FL_IOC_X_SET_DRIVER		_IOWR(FL_MAGIC, 30, int)
#define FL_IOC_SET_TIME_OUT_TIME_MS	_IOR(FL_MAGIC, 100, int)
#define FL_IOC_SET_DUTY			_IOR(FL_MAGIC, 110, int)
#define FL_IOC_SET_ONOFF		_IOR(FL_MAGIC, 115, int)
#define FL_IOC_UNINIT			_IOR(FL_MAGIC, 120, int)
#define FL_IOC_PRE_ON			_IOR(FL_MAGIC, 125, int)
#define FL_IOC_GET_PRE_ON_TIME_MS	_IOR(FL_MAGIC, 130, int)
#define FL_IOC_GET_MAIN_PART_ID		_IOR(FL_MAGIC, 155, int)
#define FL_IOC_GET_SUB_PART_ID		_IOR(FL_MAGIC, 160, int)
#define FL_IOC_GET_MAIN2_PART_ID	_IOR(FL_MAGIC, 165, int)
#define FL_IOC_GET_PART_ID		_IOR(FL_MAGIC, 166, int)
#define FL_IOC_LOW_POWER_DETECT_START	_IOR(FL_MAGIC, 175, int)
#define FL_IOC_LOW_POWER_DETECT_END	_IOR(FL_MAGIC, 180, int)
#define FL_IOC_IS_LOW_POWER		_IOR(FL_MAGIC, 182, int)
#define FL_IOC_GET_PROTOCOL_VERSION	_IOR(FL_MAGIC, 190, int)
#define FL_IOC_IS_CHARGER_READY		_IOR(FL_MAGIC, 210, int)
#define FL_IOC_SET_SCENARIO		_IOWR(FL_MAGIC, 215, int)
#define FL_IOC_IS_HARDWARE_READY	_IOR(FL_MAGIC, 220, int)
#define FL_IOC_GET_DUTY_NUMBER		_IOWR(FL_MAGIC, 225, int)
#define FL_IOC_GET_MAX_TORCH_DUTY	_IOWR(FL_MAGIC, 230, int)
#define FL_IOC_GET_DUTY_CURRENT		_IOWR(FL_MAGIC, 235, int)
#define FL_IOC_GET_HW_TIMEOUT		_IOWR(FL_MAGIC, 240, int)
#define FL_IOC_GET_HW_FAULT		_IOR(FL_MAGIC, 250, int)
#define FL_IOC_GET_HW_FAULT2		_IOR(FL_MAGIC, 251, int)

struct fl_user_arg {
	s32 type_id;
	s32 ct_id;
	s32 arg;
};

struct k10a_torch {
	struct i2c_client *client;
	struct led_classdev led;
	struct miscdevice flash;
	struct delayed_work guard;
	struct mutex lock;
	unsigned long until;
	u8 level, original, flash_duty;
	u32 flash_opens, flash_users, flash_ioctls;
	bool owns_current, owns_light, must_off, closed, flash_registered;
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

static int torch_set_locked(struct k10a_torch *t, enum led_brightness level)
{
	struct i2c_client *c = t->client;
	int ctl, current_reg, ret;

	lockdep_assert_held(&t->lock);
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

static int torch_set(struct led_classdev *led, enum led_brightness level)
{
	struct k10a_torch *t = container_of(led, struct k10a_torch, led);

	guard(mutex)(&t->lock);
	return torch_set_locked(t, level);
}

static enum led_brightness torch_get(struct led_classdev *led)
{
	struct k10a_torch *t = container_of(led, struct k10a_torch, led);

	return READ_ONCE(t->level);
}

static bool flash_uid_ok(void)
{
	return uid_eq(current_euid(), KUIDT_INIT(1047)) || capable(CAP_SYS_ADMIN);
}

static int flash_open(struct inode *inode, struct file *file)
{
	struct k10a_torch *t = container_of(file->private_data, struct k10a_torch, flash);

	if (!flash_uid_ok())
		return -EACCES;
	guard(mutex)(&t->lock);
	if (t->closed)
		return -ENODEV;
	if (t->flash_users >= 32)
		return -EMFILE;
	t->flash_users++;
	t->flash_opens++;
	file->private_data = t;
	return 0;
}

static int flash_release(struct inode *inode, struct file *file)
{
	struct k10a_torch *t = file->private_data;

	guard(mutex)(&t->lock);
	if (!--t->flash_users && t->owns_light)
		torch_off(t);
	return 0;
}

static long flash_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct k10a_torch *t = file->private_data;
	void __user *data = (void __user *)arg;
	struct fl_user_arg req;
	int status;

	if (!flash_uid_ok())
		return -EACCES;
	if (_IOC_TYPE(cmd) != FL_MAGIC)
		return -ENOTTY;
	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	/* Only rear flashlight (type_id=1, ct_id=1..2) exists on K10A. */
	if (req.type_id != 1 || req.ct_id < 1 || req.ct_id > 2)
		return -EINVAL;
	guard(mutex)(&t->lock);
	if (t->closed)
		return -ENODEV;
	t->flash_ioctls++;
	switch (cmd) {
	case FL_IOC_GET_PROTOCOL_VERSION:
		return 2;
	case FL_IOC_GET_PART_ID:
	case FL_IOC_GET_MAIN_PART_ID:
	case FL_IOC_GET_SUB_PART_ID:
	case FL_IOC_GET_MAIN2_PART_ID:
		req.arg = 1;
		break;
	case FL_IOC_IS_HARDWARE_READY:
	case FL_IOC_IS_CHARGER_READY:
		req.arg = 1;
		break;
	case FL_IOC_IS_LOW_POWER:
		req.arg = torch_allowed(t) ? 0 : 1;
		break;
	case FL_IOC_GET_DUTY_NUMBER:
		req.arg = 2;
		break;
	case FL_IOC_GET_MAX_TORCH_DUTY:
		req.arg = 1;
		break;
	case FL_IOC_GET_DUTY_CURRENT:
		if (req.arg < 0 || req.arg > 1)
			return -EINVAL;
		req.arg = req.arg == 0 ? 25 : 37;
		break;
	case FL_IOC_GET_HW_TIMEOUT:
		req.arg = 400;
		break;
	case FL_IOC_GET_PRE_ON_TIME_MS:
		req.arg = 0;
		break;
	case FL_IOC_GET_HW_FAULT:
	case FL_IOC_GET_HW_FAULT2:
		status = i2c_smbus_read_byte_data(t->client, FLEDSTAT1);
		req.arg = status < 0 ? 0 : (status & (BIT(7) | BIT(6) | BIT(3)));
		break;
	case FL_IOC_SET_DUTY:
		t->flash_duty = req.arg > 0 ? 1 : 0;
		return 0;
	case FL_IOC_SET_ONOFF:
		if (!req.arg)
			return torch_off(t);
		if (req.ct_id != 1)
			return 0;
		return torch_set_locked(t, t->flash_duty + 1);
	case FL_IOC_UNINIT:
		return torch_off(t);
	case FL_IOC_X_SET_DRIVER:
	case FL_IOC_SET_SCENARIO:
	case FL_IOC_SET_TIME_OUT_TIME_MS:
	case FL_IOC_PRE_ON:
	case FL_IOC_LOW_POWER_DETECT_START:
	case FL_IOC_LOW_POWER_DETECT_END:
		return 0;
	default:
		return -ENOTTY;
	}
	return copy_to_user(data, &req, sizeof(req)) ? -EFAULT : 0;
}

static const struct file_operations flash_ops = {
	.owner = THIS_MODULE, .open = flash_open, .release = flash_release,
	.unlocked_ioctl = flash_ioctl,
};

static void torch_quiesce(void *data)
{
	struct k10a_torch *t = data;

	if (t->flash_registered) {
		misc_deregister(&t->flash);
		t->flash_registered = false;
	}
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
	struct k10a_torch *t = i2c_get_clientdata(client);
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
			  "aicr_ma=%u cv_mv=%u ichg_ma=%u fled_en=%02x fled_status=%02x "
			  "flash_opens=%u flash_users=%u flash_ioctls=%u\n",
			  sample[0] & 15, !!(sample[1] & BIT(4)), (sample[2] >> 4) & 7,
			  states[sample[3] >> 6], !!(sample[4] & BIT(3)), (sample[5] >> 2) & 3,
			  100 + 50 * (sample[6] >> 2), 3900 + 10 * (sample[7] >> 1),
			  100 + 100 * (sample[8] >> 2), sample[9], sample[10],
			  t ? t->flash_opens : 0, t ? t->flash_users : 0,
			  t ? t->flash_ioctls : 0);
}
static DEVICE_ATTR_ADMIN_RO(power_snapshot);
static struct attribute *pmu_attrs[] = { &dev_attr_power_snapshot.attr, NULL };
ATTRIBUTE_GROUPS(pmu);

static int pmu_probe(struct i2c_client *client)
{
	struct k10a_torch *t;
	int ret;

	BUILD_BUG_ON(sizeof(struct fl_user_arg) != 12);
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
	ret = devm_led_classdev_register(&client->dev, &t->led);
	if (ret)
		return ret;
	t->flash = (struct miscdevice){
		.minor = MISC_DYNAMIC_MINOR,
		.name = "flashlight",
		.fops = &flash_ops,
		.parent = &client->dev,
		.mode = 0600,
	};
	ret = misc_register(&t->flash);
	if (ret)
		return ret;
	t->flash_registered = true;
	return 0;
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
MODULE_DESCRIPTION("K10A MT6360 status, bounded torch, and camera flashlight");
