// SPDX-License-Identifier: GPL-2.0-only
// MT6360 PMU observer + full dual-channel FLED1/FLED2 torch & strobe driver
// for chopin, matching stock 4.14 /dev/flashlight and /sys/class/leds/led:torch_*.
#include <linux/capability.h>
#include <linux/cred.h>
#include <linux/delay.h>
#include <linux/extcon-provider.h>
#include <linux/i2c.h>
#include <linux/ioctl.h>
#include <linux/leds.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/uaccess.h>
#include <linux/usb/typec.h>
#include <linux/workqueue.h>

#define PMU_INFO	0x00
#define CHG_CTRL1	0x11
#define CHG_CTRL2	0x12
#define CHG_CTRL3	0x13
#define CHG_CTRL4	0x14
#define CHG_CTRL7	0x17
#define DEVICE_TYPE	0x22
#define USB_STATUS	0x27
#define CHG_STAT	0x4a
#define FLED_STRB_TO	0x73
#define FLED1_ISTRB	0x74
#define FLED1_ITOR	0x75
#define FLED2_ISTRB	0x78
#define FLED2_ITOR	0x79
#define FLEDEN		0x7e
#define CHGSTAT2	0xe1
#define FOD_STAT	0xe7
#define FLEDSTAT1	0xe9

#define FLED_TORCHEN	BIT(3)
#define FLED_STROBEN	BIT(2)
#define FLED_CSEN1	BIT(1)
#define FLED_CSEN2	BIT(0)
#define FLED_ALL_BITS	(FLED_TORCHEN | FLED_STROBEN | FLED_CSEN1 | FLED_CSEN2)

#define FLED_DUTY_NUM		26
#define FLED_MAX_TORCH_DUTY	11

/* MTK flashlight v2 user ABI */
#define FL_MAGIC			'S'
#define FL_IOC_X_SET_DRIVER		_IOWR(FL_MAGIC, 30, int)
#define FL_IOC_SET_TIME_OUT_TIME_MS	_IOR(FL_MAGIC, 100, int)
#define FL_IOC_SET_DUTY			_IOR(FL_MAGIC, 110, int)
#define FL_IOC_SET_ONOFF		_IOR(FL_MAGIC, 115, int)
#define FL_IOC_UNINIT			_IOR(FL_MAGIC, 120, int)
#define FL_IOC_PRE_ON			_IOR(FL_MAGIC, 125, int)
#define FL_IOC_GET_PRE_ON_TIME_MS	_IOR(FL_MAGIC, 130, int)
#define FL_IOC_GET_PRE_ON_TIME_MS_DUTY	_IOR(FL_MAGIC, 131, int)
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

/* Stock MT6360 26-level current table (mA): 0..11 torch (25..400), 12..25 strobe (450..1500). */
static const u16 fled_duty_ma[FLED_DUTY_NUM] = {
	25, 50, 75, 100, 125, 150, 175, 200, 250, 300, 350, 400,
	450, 500, 550, 600, 650, 700, 750, 800, 900, 1000, 1100, 1200, 1350, 1500,
};

struct fl_user_arg {
	s32 type_id;
	s32 ct_id;
	s32 arg;
};

struct k10a_torch;

struct k10a_led_ch {
	struct led_classdev cdev;
	struct k10a_torch *parent;
	u8 mask; /* BIT(0)=FLED1, BIT(1)=FLED2 */
	u8 brightness;
};

struct k10a_torch {
	struct i2c_client *client;
	struct k10a_led_ch leds[5];
	struct miscdevice flash;
	struct mutex lock;
	struct delayed_work chg_work;
	struct power_supply *ac_psy;
	struct typec_port *typec_port;
	struct typec_partner *typec_partner;
	struct extcon_dev *edev;
	bool usb_attached;
	bool ac_online;
	u8 usb_port_type;
	u16 chg_aicr_ma;
	u16 chg_ichg_ma;
	u16 chg_cv_mv;
	u8 duty[2];
	u8 active_mask;
	bool strobe_active;
	u16 timeout_ms[2];
	u32 flash_opens, flash_users, flash_ioctls;
	bool closed, flash_registered;
};

static bool torch_allowed(struct k10a_torch *t)
{
	int status, input;
#ifndef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
	struct power_supply *psy = power_supply_get_by_name("battery");
	union power_supply_propval temp, capacity;
	bool good;

	if (!psy)
		return false;
	/* Match stock 4.14 mtktsbattery severe threshold (55.0 C). */
	good = !power_supply_get_property(psy, POWER_SUPPLY_PROP_TEMP, &temp) &&
		!power_supply_get_property(psy, POWER_SUPPLY_PROP_CAPACITY, &capacity) &&
		temp.intval > 0 && temp.intval < 550 && capacity.intval > 5 &&
		capacity.intval <= 100;
	power_supply_put(psy);
	if (!good)
		return false;
#endif
	status = i2c_smbus_read_byte_data(t->client, FLEDSTAT1);
	input = i2c_smbus_read_byte_data(t->client, CHGSTAT2);
	return status >= 0 && input >= 0 && !(status & (BIT(7) | BIT(6))) &&
		!(input & BIT(3));
}

static int fled_update_bits(struct i2c_client *c, u8 reg, u8 mask, u8 val)
{
	int cur = i2c_smbus_read_byte_data(c, reg);
	u8 next;

	if (cur < 0)
		return cur;
	next = (cur & ~mask) | (val & mask);
	if (next == cur)
		return 0;
	return i2c_smbus_write_byte_data(c, reg, next);
}

static u8 fled_itor_code(u16 ma)
{
	u32 ua = clamp_t(u32, (u32)ma * 1000U, 25000U, 400000U);

	return (ua - 25000U) / 12500U;
}

static u8 fled_istrb_code(u16 ma)
{
	u32 ua = clamp_t(u32, (u32)ma * 1000U, 50000U, 1500000U);

	return (ua - 50000U) / 12500U;
}

static u8 fled_strbto_code(u16 ms)
{
	u32 us = clamp_t(u32, (u32)ms * 1000U, 64000U, 2432000U);

	return (us - 64000U) / 32000U;
}

static int fled_all_off(struct k10a_torch *t)
{
	int i, ret = 0;

	for (i = 0; i < 3; ++i) {
		ret = fled_update_bits(t->client, FLEDEN, FLED_ALL_BITS, 0);
		if (!ret)
			break;
		usleep_range(1000, 2000);
	}
	t->active_mask = 0;
	t->strobe_active = false;
	for (i = 0; i < ARRAY_SIZE(t->leds); i++)
		WRITE_ONCE(t->leds[i].brightness, 0);
	return ret;
}

static int fled_apply_channel(struct k10a_torch *t, int ch, bool on, u16 ma, bool strobe)
{
	struct i2c_client *c = t->client;
	u8 cs_bit = ch == 0 ? FLED_CSEN1 : FLED_CSEN2;
	u8 itor_reg = ch == 0 ? FLED1_ITOR : FLED2_ITOR;
	u8 istrb_reg = ch == 0 ? FLED1_ISTRB : FLED2_ISTRB;
	u8 new_mask, en_val;
	int ret;

	lockdep_assert_held(&t->lock);
	if (t->closed)
		return -ENODEV;
	if (!on) {
		new_mask = t->active_mask & ~BIT(ch);
		en_val = 0;
		if (new_mask) {
			en_val = (t->strobe_active ? FLED_STROBEN : FLED_TORCHEN);
			if (new_mask & BIT(0))
				en_val |= FLED_CSEN1;
			if (new_mask & BIT(1))
				en_val |= FLED_CSEN2;
		}
		ret = fled_update_bits(c, FLEDEN, FLED_ALL_BITS, en_val);
		if (!ret) {
			t->active_mask = new_mask;
			if (!new_mask)
				t->strobe_active = false;
		}
		return ret;
	}
	if (i2c_smbus_read_byte_data(c, PMU_INFO) != 0x53 || !torch_allowed(t)) {
		fled_all_off(t);
		return -EAGAIN;
	}
	if (strobe) {
		u16 to_ms = t->timeout_ms[ch] ?: 400;

		ret = fled_update_bits(c, FLED_STRB_TO, GENMASK(6, 0), fled_strbto_code(to_ms));
		if (!ret)
			ret = fled_update_bits(c, istrb_reg, GENMASK(6, 0), fled_istrb_code(ma));
	} else {
		ret = fled_update_bits(c, itor_reg, GENMASK(4, 0), fled_itor_code(ma));
	}
	if (ret)
		return ret;

	new_mask = t->active_mask | BIT(ch);
	en_val = (strobe ? FLED_STROBEN : FLED_TORCHEN) |
		 ((new_mask & BIT(0)) ? FLED_CSEN1 : 0) |
		 ((new_mask & BIT(1)) ? FLED_CSEN2 : 0);
	/* Ensure mode switch clears the opposite mode cleanly before enabling. */
	if (t->active_mask && t->strobe_active != strobe)
		fled_update_bits(c, FLEDEN, FLED_TORCHEN | FLED_STROBEN, 0);
	ret = fled_update_bits(c, FLEDEN, FLED_ALL_BITS, en_val);
	if (ret) {
		fled_update_bits(c, FLEDEN, cs_bit, 0);
		return ret;
	}
	t->active_mask = new_mask;
	t->strobe_active = strobe;
	return 0;
}

static int led_ch_set(struct led_classdev *cdev, enum led_brightness level)
{
	struct k10a_led_ch *ch = container_of(cdev, struct k10a_led_ch, cdev);
	struct k10a_torch *t = ch->parent;
	u16 ma = level ? clamp_t(u16, 25 + ((u32)level * 375U) / 255U, 25, 400) : 0;
	int ret = 0;

	guard(mutex)(&t->lock);
	if (level == LED_OFF) {
		if (ch->mask & BIT(0))
			ret = fled_apply_channel(t, 0, false, 0, false);
		if (!ret && (ch->mask & BIT(1)))
			ret = fled_apply_channel(t, 1, false, 0, false);
		if (!ret)
			WRITE_ONCE(ch->brightness, 0);
		return ret;
	}
	if (ch->mask & BIT(0))
		ret = fled_apply_channel(t, 0, true, ma, false);
	if (!ret && (ch->mask & BIT(1)))
		ret = fled_apply_channel(t, 1, true, ma, false);
	if (!ret)
		WRITE_ONCE(ch->brightness, min_t(u32, level, 255));
	return ret;
}

static enum led_brightness led_ch_get(struct led_classdev *cdev)
{
	struct k10a_led_ch *ch = container_of(cdev, struct k10a_led_ch, cdev);

	return READ_ONCE(ch->brightness);
}

static bool flash_uid_ok(void)
{
	return uid_eq(current_euid(), KUIDT_INIT(1047)) ||
	       uid_eq(current_euid(), KUIDT_INIT(1000)) ||
	       capable(CAP_SYS_ADMIN);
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
	if (!--t->flash_users && t->active_mask)
		fled_all_off(t);
	return 0;
}

static long flash_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct k10a_torch *t = file->private_data;
	void __user *data = (void __user *)arg;
	struct fl_user_arg req;
	int status, ch;

	if (!flash_uid_ok())
		return -EACCES;
	if (_IOC_TYPE(cmd) != FL_MAGIC)
		return -ENOTTY;
	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	/* Rear dual-LED flashlight: type_id=1, ct_id=1 (FLED1) or ct_id=2 (FLED2). */
	if (req.type_id != 1 || req.ct_id < 1 || req.ct_id > 2)
		return -EINVAL;
	ch = req.ct_id - 1;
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
		req.arg = FLED_DUTY_NUM;
		break;
	case FL_IOC_GET_MAX_TORCH_DUTY:
		req.arg = FLED_MAX_TORCH_DUTY;
		break;
	case FL_IOC_GET_DUTY_CURRENT:
		if (req.arg < 0 || req.arg >= FLED_DUTY_NUM)
			return -EINVAL;
		req.arg = fled_duty_ma[req.arg];
		break;
	case FL_IOC_GET_HW_TIMEOUT:
		req.arg = t->timeout_ms[ch] ?: 400;
		break;
	case FL_IOC_SET_TIME_OUT_TIME_MS:
		t->timeout_ms[ch] = clamp_t(int, req.arg, 64, 2432);
		return 0;
	case FL_IOC_GET_PRE_ON_TIME_MS:
	case FL_IOC_GET_PRE_ON_TIME_MS_DUTY:
		req.arg = 0;
		break;
	case FL_IOC_GET_HW_FAULT:
	case FL_IOC_GET_HW_FAULT2:
		status = i2c_smbus_read_byte_data(t->client, FLEDSTAT1);
		req.arg = status < 0 ? 0 : (status & (BIT(7) | BIT(6) | BIT(3)));
		break;
	case FL_IOC_SET_DUTY:
		t->duty[ch] = clamp_t(int, req.arg, 0, FLED_DUTY_NUM - 1);
		return 0;
	case FL_IOC_SET_ONOFF: {
		u8 d = t->duty[ch];
		bool strobe = d > FLED_MAX_TORCH_DUTY;

		return fled_apply_channel(t, ch, req.arg != 0, fled_duty_ma[d], strobe);
	}
	case FL_IOC_UNINIT:
		return fled_apply_channel(t, ch, false, 0, false);
	case FL_IOC_X_SET_DRIVER:
	case FL_IOC_SET_SCENARIO:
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

/* MT6360 charger active management + AC power_supply + Type-C/extcon reporting. */
static const unsigned int chopin_extcon_cables[] = {
	EXTCON_USB,
	EXTCON_USB_HOST,
	EXTCON_NONE,
};

static enum power_supply_property ac_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
};

static int ac_get_prop(struct power_supply *psy, enum power_supply_property psp,
		       union power_supply_propval *val)
{
	struct k10a_torch *t = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = READ_ONCE(t->ac_online) ? 1 : 0;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		val->intval = (int)READ_ONCE(t->chg_aicr_ma) * 1000;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		val->intval = 5000000;
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct power_supply_desc ac_desc = {
	.name = "ac",
	.type = POWER_SUPPLY_TYPE_MAINS,
	.properties = ac_props,
	.num_properties = ARRAY_SIZE(ac_props),
	.get_property = ac_get_prop,
};

static void chg_sync_typec(struct k10a_torch *t, bool attached, u8 port)
{
	struct typec_partner_desc pdesc = {};

	if (t->edev) {
		extcon_set_state_sync(t->edev, EXTCON_USB, attached);
		extcon_set_state_sync(t->edev, EXTCON_USB_HOST, false);
	}
	if (!t->typec_port)
		return;
	if (attached) {
		typec_set_pwr_role(t->typec_port, TYPEC_SINK);
		typec_set_data_role(t->typec_port, TYPEC_DEVICE);
		typec_set_pwr_opmode(t->typec_port,
				     (port == 4 || port == 5 || port == 6) ?
				     TYPEC_PWR_MODE_3_0A : TYPEC_PWR_MODE_USB);
		if (!t->typec_partner) {
			pdesc.usb_pd = 0;
			pdesc.accessory = TYPEC_ACCESSORY_NONE;
			t->typec_partner = typec_register_partner(t->typec_port, &pdesc);
			if (IS_ERR(t->typec_partner))
				t->typec_partner = NULL;
		}
	} else {
		if (t->typec_partner) {
			typec_unregister_partner(t->typec_partner);
			t->typec_partner = NULL;
		}
		typec_set_pwr_opmode(t->typec_port, TYPEC_PWR_MODE_USB);
	}
}

/* Program MT6360 AICR / ICHG / CV cleanly based on detected BC1.2 port type
 * (SDP=500mA, CDP=1500mA, DCP/Apple/Non-Std=2000mA, CV=4450mV matching BQ27Z561).
 */
static void chg_apply_policy(struct k10a_torch *t)
{
	struct i2c_client *c = t->client;
	int fod, usb_st, batt_temp = 250;
	u8 port, aicr_code, ichg_code, cv_code;
	u16 target_aicr, target_ichg, target_cv = 4450;
	bool attached, is_ac;
#ifndef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
	struct power_supply *psy;
	union power_supply_propval pv;
#endif

	fod = i2c_smbus_read_byte_data(c, FOD_STAT);
	usb_st = i2c_smbus_read_byte_data(c, USB_STATUS);
	if (fod < 0 || usb_st < 0)
		return;
	attached = !!(fod & BIT(4));
	port = (usb_st >> 4) & 7;

	/* MT6360 USB_STATUS[6:4]: 2=SDP, 3=Non-Std/CDP, 4=DCP, 5=CDP, 6=Apple/DCP */
	switch (port) {
	case 4: /* DCP */
	case 6: /* Non-std / high-current adapter */
		target_aicr = 2500;
		target_ichg = 3000;
		is_ac = attached;
		break;
	case 3: /* Non-std / CDP */
	case 5: /* CDP */
		target_aicr = 1500;
		target_ichg = 1500;
		is_ac = false;
		break;
	case 2: /* SDP (PC USB) */
		target_aicr = 500;
		target_ichg = 500;
		is_ac = false;
		break;
	default:
		target_aicr = 500;
		target_ichg = 500;
		is_ac = false;
		break;
	}

#ifndef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
	psy = power_supply_get_by_name("battery");
	if (psy) {
		if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_TEMP, &pv))
			batt_temp = pv.intval;
		power_supply_put(psy);
	}
	/* Stock JEITA taper above 45 C (500 mA / 4.20 V) and stop >= 55 C. */
	if (batt_temp >= 550) {
		target_ichg = 100;
		target_aicr = 500;
		target_cv = 4200;
	} else if (batt_temp >= 450) {
		target_aicr = min_t(u16, target_aicr, 1000);
		target_ichg = min_t(u16, target_ichg, 1000);
		target_cv = 4250;
	}
#else
	(void)batt_temp;
#endif

	if (attached && (target_aicr != READ_ONCE(t->chg_aicr_ma) ||
			 target_ichg != READ_ONCE(t->chg_ichg_ma) ||
			 target_cv != READ_ONCE(t->chg_cv_mv) ||
			 !t->usb_attached)) {
		/* Select AICR limit source = 2 (AICR register), disable ILIM_EN override. */
		fled_update_bits(c, CHG_CTRL2, GENMASK(3, 2), 2 << 2);
		aicr_code = (clamp_t(u16, target_aicr, 100, 3250) - 100) / 50;
		ichg_code = (clamp_t(u16, target_ichg, 100, 5000) - 100) / 100;
		cv_code = (clamp_t(u16, target_cv, 3900, 4450) - 3900) / 10;
		fled_update_bits(c, CHG_CTRL3, GENMASK(7, 2) | BIT(0), aicr_code << 2);
		fled_update_bits(c, CHG_CTRL4, GENMASK(7, 1), cv_code << 1);
		fled_update_bits(c, CHG_CTRL7, GENMASK(7, 2), ichg_code << 2);
	}

	WRITE_ONCE(t->chg_aicr_ma, attached ? target_aicr : 0);
	WRITE_ONCE(t->chg_ichg_ma, attached ? target_ichg : 0);
	WRITE_ONCE(t->chg_cv_mv, target_cv);
	if (attached != t->usb_attached || port != t->usb_port_type) {
		t->usb_attached = attached;
		t->usb_port_type = port;
		chg_sync_typec(t, attached, port);
	}
	if (is_ac != READ_ONCE(t->ac_online)) {
		WRITE_ONCE(t->ac_online, is_ac);
		if (t->ac_psy)
			power_supply_changed(t->ac_psy);
	}
}

static void chg_poll_work(struct work_struct *work)
{
	struct k10a_torch *t = container_of(to_delayed_work(work), struct k10a_torch, chg_work);

	mutex_lock(&t->lock);
	if (!t->closed)
		chg_apply_policy(t);
	mutex_unlock(&t->lock);
	if (!READ_ONCE(t->closed))
		queue_delayed_work(system_freezable_wq, &t->chg_work, 3 * HZ);
}

static void torch_quiesce(void *data)
{
	struct k10a_torch *t = data;

	mutex_lock(&t->lock);
	t->closed = true;
	fled_all_off(t);
	mutex_unlock(&t->lock);
	cancel_delayed_work_sync(&t->chg_work);
	if (t->typec_partner) {
		typec_unregister_partner(t->typec_partner);
		t->typec_partner = NULL;
	}
	if (t->typec_port) {
		typec_unregister_port(t->typec_port);
		t->typec_port = NULL;
	}
	if (t->flash_registered) {
		misc_deregister(&t->flash);
		t->flash_registered = false;
	}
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
	static const struct {
		const char *name;
		u8 mask;
	} led_defs[5] = {
		{ "led:torch_0", BIT(0) },
		{ "led:torch_1", BIT(1) },
		{ "torch-light0", BIT(0) | BIT(1) },
		{ "led:switch_0", BIT(0) | BIT(1) },
		{ "chopin:torch", BIT(0) | BIT(1) },
	};
	struct k10a_torch *t;
	int i, ret;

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
	t->client = client;
	t->timeout_ms[0] = 400;
	t->timeout_ms[1] = 400;
	i2c_set_clientdata(client, t);
	ret = devm_add_action_or_reset(&client->dev, torch_quiesce, t);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(led_defs); i++) {
		t->leds[i].parent = t;
		t->leds[i].mask = led_defs[i].mask;
		t->leds[i].cdev.name = led_defs[i].name;
		t->leds[i].cdev.max_brightness = 255;
		t->leds[i].cdev.brightness_set_blocking = led_ch_set;
		t->leds[i].cdev.brightness_get = led_ch_get;
		ret = devm_led_classdev_register(&client->dev, &t->leds[i].cdev);
		if (ret)
			return ret;
	}
	t->flash = (struct miscdevice){
		.minor = MISC_DYNAMIC_MINOR,
		.name = "flashlight",
		.fops = &flash_ops,
		.parent = &client->dev,
		.mode = 0660,
	};
	ret = misc_register(&t->flash);
	if (ret)
		return ret;
	t->flash_registered = true;

	{
		struct power_supply_config ac_cfg = { .drv_data = t };
		struct typec_capability cap = {
			.type = TYPEC_PORT_DRP,
			.data = TYPEC_PORT_DRD,
			.prefer_role = TYPEC_SINK,
			.revision = 0x0120,
			.pd_revision = 0x0300,
			.driver_data = t,
		};

		t->ac_psy = devm_power_supply_register(&client->dev, &ac_desc, &ac_cfg);
		if (IS_ERR(t->ac_psy)) {
			dev_warn(&client->dev, "ac psy registration failed: %ld\n",
				 PTR_ERR(t->ac_psy));
			t->ac_psy = NULL;
		}
		t->edev = devm_extcon_dev_allocate(&client->dev, chopin_extcon_cables);
		if (!IS_ERR(t->edev) && devm_extcon_dev_register(&client->dev, t->edev))
			t->edev = NULL;
		else if (IS_ERR(t->edev))
			t->edev = NULL;
		t->typec_port = typec_register_port(&client->dev, &cap);
		if (IS_ERR(t->typec_port)) {
			dev_warn(&client->dev, "typec port registration failed: %ld\n",
				 PTR_ERR(t->typec_port));
			t->typec_port = NULL;
		}
	}
	INIT_DELAYED_WORK(&t->chg_work, chg_poll_work);
	queue_delayed_work(system_freezable_wq, &t->chg_work, HZ);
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
MODULE_DESCRIPTION("Chopin MT6360 PMU observer and full dual-channel torch/strobe driver");
MODULE_LICENSE("GPL");
