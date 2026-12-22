// SPDX-License-Identifier: GPL-2.0-only
// MT6360 PMU, TCPCI and dual-channel FLED1/FLED2 torch & strobe driver
// for chopin, matching stock 4.14 /dev/flashlight and /sys/class/leds/led:torch_*.
#include <linux/bitfield.h>
#include <linux/capability.h>
#include <linux/cred.h>
#include <linux/delay.h>
#include <linux/extcon-provider.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/ioctl.h>
#include <linux/leds.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/uaccess.h>
#include <linux/usb/role.h>
#include <linux/usb/tcpci.h>
#include <linux/usb/tcpm.h>
#include <linux/workqueue.h>

#define PMU_INFO	0x00
#define CHG_CTRL1	0x11
#define CHG_CTRL2	0x12
#define CHG_CTRL3	0x13
#define CHG_CTRL4	0x14
#define CHG_CTRL5	0x15
#define CHG_CTRL6	0x16
#define HZ_EN		BIT(2)
#define CHG_EN		BIT(0)
#define CHG_CTRL7	0x17
#define CHG_CTRL10	0x1a
#define OPA_MODE	BIT(0)
#define VOBST		GENMASK(7, 2)
#define OTG_OC		GENMASK(2, 0)
#define MT6360_MT_ST1	0x9b
#define MT6360_SAFE0V	BIT(1)
#define MT6360_ALERTS	(TCPC_ALERT_CC_STATUS | TCPC_ALERT_POWER_STATUS | \
			 TCPC_ALERT_RX_STATUS | TCPC_ALERT_RX_HARD_RST | \
			 TCPC_ALERT_TX_FAILED | TCPC_ALERT_TX_DISCARDED | TCPC_ALERT_TX_SUCCESS)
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
	struct tcpci_data tcpc;
	struct tcpci *tcpci;
	struct usb_role_switch *role_sw;
	struct delayed_work otg_check;
	bool irq_live;
	bool pd_ready;
	bool sourcing;
	bool stop_boost;
	bool usb_host;
	struct extcon_dev *edev;
	bool usb_attached;
	bool ac_online;
	struct power_supply *usb_psy;
	const char *pd_name;
	int usb_type, source_mv, source_ma;
	bool inhibit, stop_pending, bound, qc;
	bool sink_enabled;
	bool release_pps, dual, blocked;
	enum { PPS_IDLE, PPS_REQUEST, PPS_SETTLE, PPS_RUN } pps;
	int pps_mv, pps_ma;
	unsigned long refresh_pps, qc_after;
	u8 duty[2];
	u8 active_mask;
	bool strobe_active;
	u16 timeout_ms[2];
	u32 flash_opens, flash_users, flash_ioctls;
	bool manage_charger;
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

extern int chopin_charge_bind(int (*suspend)(void *, bool), void *data);
extern int chopin_cp_control(int mv, int vbat, bool dual, bool start, int *ibus, int *ibat);
extern int chopin_battery_sample(int *mv, int *ma, int *soc, int *temp);
extern int chopin_hvdcp(bool allow);

static enum power_supply_property ac_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
};

static int ac_get_prop(struct power_supply *psy, enum power_supply_property psp,
		       union power_supply_propval *val)
{
	struct k10a_torch *t = power_supply_get_drvdata(psy);
	bool present = READ_ONCE(t->usb_attached);
	bool ac = psy->desc->type == POWER_SUPPLY_TYPE_MAINS;

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = present && (!ac || READ_ONCE(t->ac_online));
		break;
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = present && !READ_ONCE(t->inhibit) &&
			      (!ac || READ_ONCE(t->ac_online));
		break;
	case POWER_SUPPLY_PROP_USB_TYPE:
		val->intval = READ_ONCE(t->usb_type);
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		val->intval = READ_ONCE(t->source_ma) * 1000;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		val->intval = READ_ONCE(t->source_mv) * 1000;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = present ? READ_ONCE(t->source_mv) * 1000 : 0;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static ssize_t real_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = power_supply_get_drvdata(dev_get_drvdata(dev));
	const char *type;

	switch (READ_ONCE(t->usb_type)) {
	case POWER_SUPPLY_USB_TYPE_PD:
	case POWER_SUPPLY_USB_TYPE_PD_PPS: type = "USB_PD"; break;
	case POWER_SUPPLY_USB_TYPE_DCP: type = READ_ONCE(t->qc) ? "USB_HVDCP" : "USB_DCP"; break;
	case POWER_SUPPLY_USB_TYPE_CDP: type = "USB_CDP"; break;
	case POWER_SUPPLY_USB_TYPE_SDP: type = "USB"; break;
	default: type = "Unknown"; break;
	}
	return sysfs_emit(buf, "%s\n", type);
}
static ssize_t quick_charge_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = power_supply_get_drvdata(dev_get_drvdata(dev));
	int qtype = 0;

	switch (READ_ONCE(t->usb_type)) {
	case POWER_SUPPLY_USB_TYPE_PD_PPS: qtype = 3; break;
	case POWER_SUPPLY_USB_TYPE_PD: qtype = 2; break;
	case POWER_SUPPLY_USB_TYPE_DCP: qtype = READ_ONCE(t->qc) ? 1 : 0; break;
	default: qtype = 0; break;
	}
	return sysfs_emit(buf, "%d\n", qtype);
}
static DEVICE_ATTR_RO(quick_charge_type);

static ssize_t pd_active_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = power_supply_get_drvdata(dev_get_drvdata(dev));
	enum power_supply_usb_type ut = READ_ONCE(t->usb_type);
	int active = (ut == POWER_SUPPLY_USB_TYPE_PD_PPS) ? 2 :
		     (ut == POWER_SUPPLY_USB_TYPE_PD) ? 1 : 0;

	return sysfs_emit(buf, "%d\n", active);
}
static DEVICE_ATTR_RO(pd_active);

static ssize_t pd_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = power_supply_get_drvdata(dev_get_drvdata(dev));
	enum power_supply_usb_type ut = READ_ONCE(t->usb_type);
	/* Match stock power_supply.h PD enum: 0=none, 2=PD30, 3=APDO/PPS */
	int pt = (ut == POWER_SUPPLY_USB_TYPE_PD_PPS) ? 3 :
		 (ut == POWER_SUPPLY_USB_TYPE_PD) ? 2 : 0;

	return sysfs_emit(buf, "%d\n", pt);
}
static DEVICE_ATTR_RO(pd_type);

static ssize_t fastcharge_mode_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = power_supply_get_drvdata(dev_get_drvdata(dev));
	enum power_supply_usb_type ut = READ_ONCE(t->usb_type);
	int fast = (ut == POWER_SUPPLY_USB_TYPE_PD_PPS || READ_ONCE(t->qc) ||
		    READ_ONCE(t->source_mv) >= 9000) ? 1 : 0;

	return sysfs_emit(buf, "%d\n", fast);
}
static DEVICE_ATTR_RO(fastcharge_mode);

static ssize_t input_current_now_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = power_supply_get_drvdata(dev_get_drvdata(dev));
	int ua = (READ_ONCE(t->usb_attached) && !READ_ONCE(t->inhibit)) ?
		 READ_ONCE(t->source_ma) * 1000 : 0;

	return sysfs_emit(buf, "%d\n", ua);
}
static DEVICE_ATTR_RO(input_current_now);

static DEVICE_ATTR_RO(real_type);
static struct attribute *source_attrs[] = {
	&dev_attr_real_type.attr,
	&dev_attr_quick_charge_type.attr,
	&dev_attr_pd_active.attr,
	&dev_attr_pd_type.attr,
	&dev_attr_fastcharge_mode.attr,
	&dev_attr_input_current_now.attr,
	NULL,
};
ATTRIBUTE_GROUPS(source);

#define CHOPIN_USB_TYPES (BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) | BIT(POWER_SUPPLY_USB_TYPE_SDP) | \
			  BIT(POWER_SUPPLY_USB_TYPE_CDP) | BIT(POWER_SUPPLY_USB_TYPE_DCP) | \
			  BIT(POWER_SUPPLY_USB_TYPE_PD) | BIT(POWER_SUPPLY_USB_TYPE_PD_PPS))

static const struct power_supply_desc ac_desc = {
	.name = "ac",
	.type = POWER_SUPPLY_TYPE_MAINS,
	.usb_types = CHOPIN_USB_TYPES,
	.properties = ac_props,
	.num_properties = ARRAY_SIZE(ac_props),
	.get_property = ac_get_prop,
};

static const struct power_supply_desc usb_desc = {
	.name = "usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.usb_types = CHOPIN_USB_TYPES,
	.properties = ac_props,
	.num_properties = ARRAY_SIZE(ac_props),
	.get_property = ac_get_prop,
};

static int chg_stop(struct k10a_torch *t, bool hz);

/* Only the TCPC policy engine can request VBUS. MTU3 starts its host
 * controller before selecting the default device role, and a data swap
 * alone must never enable the boost converter.
 */
static int mt6360_boost_off(struct k10a_torch *t)
{
	int i, ret;

	lockdep_assert_held(&t->lock);
	t->stop_boost = true;
	for (i = 0; i < 3; i++) {
		ret = fled_update_bits(t->client, CHG_CTRL1, OPA_MODE, 0);
		if (!ret) {
			ret = i2c_smbus_read_byte_data(t->client, CHG_CTRL1);
			if (ret >= 0 && !(ret & OPA_MODE)) {
				t->sourcing = false;
				t->stop_boost = false;
				return 0;
			}
		}
		usleep_range(1000, 2000);
	}
	dev_err_ratelimited(&t->client->dev, "cannot confirm VBUS off\n");
	if (!t->closed)
		mod_delayed_work(system_freezable_wq, &t->otg_check, msecs_to_jiffies(50));
	return ret < 0 ? ret : -EIO;
}

/* Only one Rd is a normal sink. Exclude toggling, local Rd, Ra/Ra and
 * debug accessories. An open or Ra termination on the other pin is OK.
 */
static bool mt6360_has_sink(struct regmap *map)
{
	unsigned int role, cc, cc1, cc2;

	if (regmap_read(map, TCPC_ROLE_CTRL, &role) ||
	    regmap_read(map, TCPC_CC_STATUS, &cc) ||
	    (role & TCPC_ROLE_CTRL_DRP) ||
	    (cc & (TCPC_CC_STATUS_TOGGLING | TCPC_CC_STATUS_TERM)))
		return false;
	cc1 = FIELD_GET(TCPC_CC_STATUS_CC1, cc);
	cc2 = FIELD_GET(TCPC_CC_STATUS_CC2, cc);
	return (cc1 == 2 && cc2 <= 1 &&
		FIELD_GET(TCPC_ROLE_CTRL_CC1, role) == TCPC_ROLE_CTRL_CC_RP) ||
	       (cc2 == 2 && cc1 <= 1 &&
		FIELD_GET(TCPC_ROLE_CTRL_CC2, role) == TCPC_ROLE_CTRL_CC_RP);
}

static int mt6360_set_vbus(struct tcpci *port, struct tcpci_data *data, bool source, bool sink)
{
	struct k10a_torch *t = container_of(data, struct k10a_torch, tcpc);
	struct i2c_client *c = t->client;
	unsigned int status;
	int ret;

	guard(mutex)(&t->lock);
	/* Positive return bypasses generic TCPCI source/sink commands. */
	t->sink_enabled = sink && !source;
	if (!sink && !t->closed && !t->sourcing && t->manage_charger && t->irq_live) {
		ret = chg_stop(t, t->inhibit);
		if (chopin_hvdcp(false))
			ret = -EIO;
		t->qc_after = 0;
		mod_delayed_work(system_freezable_wq, &t->chg_work, 0);
		if (source && ret)
			return ret;
	}
	if (!source)
		return mt6360_boost_off(t) ?: 1;
	if (t->closed || !READ_ONCE(t->irq_live) || !READ_ONCE(t->pd_ready) ||
	    t->stop_boost || sink)
		return -EBUSY;
	if (t->sourcing) {
		if (mt6360_has_sink(data->regmap))
			return 1;
		mt6360_boost_off(t);
		return -ENOTCONN;
	}

	/* VOBST = 4425 + 23 * 25 mV. Stock OTG_OC table rounds the
	 * 1500 mA source PDO up to 1800 mA (index 4).
	 */
	ret = fled_update_bits(c, CHG_CTRL5, VOBST, FIELD_PREP(VOBST, 23));
	if (!ret)
		ret = fled_update_bits(c, CHG_CTRL10, OTG_OC, FIELD_PREP(OTG_OC, 4));
	if (ret)
		return ret;
	ret = i2c_smbus_read_byte_data(c, CHG_CTRL5);
	if (ret < 0 || FIELD_GET(VOBST, ret) != 23)
		return ret < 0 ? ret : -EIO;
	ret = i2c_smbus_read_byte_data(c, CHG_CTRL10);
	if (ret < 0 || FIELD_GET(OTG_OC, ret) != 4)
		return ret < 0 ? ret : -EIO;
	ret = i2c_smbus_read_byte_data(c, FOD_STAT);
	if (ret < 0 || (ret & BIT(4)) ||
	    regmap_read(data->regmap, TCPC_POWER_STATUS, &status) ||
	    (status & (TCPC_POWER_STATUS_UNINIT | TCPC_POWER_STATUS_VBUS_PRES)) ||
	    regmap_read(data->regmap, MT6360_MT_ST1, &status) ||
	    !(status & MT6360_SAFE0V) || !mt6360_has_sink(data->regmap))
		return -EBUSY;

	ret = fled_update_bits(c, CHG_CTRL1, OPA_MODE, OPA_MODE);
	if (!ret)
		ret = i2c_smbus_read_byte_data(c, CHG_CTRL1);
	if (ret < 0 || !(ret & OPA_MODE)) {
		mt6360_boost_off(t);
		return ret < 0 ? ret : -EIO;
	}
	t->sourcing = true;
	mod_delayed_work(system_freezable_wq, &t->otg_check, msecs_to_jiffies(100));
	return 1;
}

/* IRQ-driven TCPM normally handles detach. Fail closed on lost interrupts,
 * boost protection trips or a broken connection to the controller.
 */
static void mt6360_otg_check(struct work_struct *work)
{
	struct k10a_torch *t = container_of(to_delayed_work(work), struct k10a_torch, otg_check);
	int ctrl;

	guard(mutex)(&t->lock);
	if (t->closed)
		return;
	if (t->stop_boost) {
		mt6360_boost_off(t);
		return;
	}
	if (!t->sourcing)
		return;
	ctrl = i2c_smbus_read_byte_data(t->client, CHG_CTRL1);
	if (ctrl < 0 || !(ctrl & OPA_MODE) || !mt6360_has_sink(t->tcpc.regmap)) {
		mt6360_boost_off(t);
		tcpm_cc_change(tcpci_get_tcpm_port(t->tcpci));
		tcpm_vbus_change(tcpci_get_tcpm_port(t->tcpci));
		return;
	}
	mod_delayed_work(system_freezable_wq, &t->otg_check, msecs_to_jiffies(100));
}

static irqreturn_t mt6360_pd_irq(int irq, void *arg)
{
	struct k10a_torch *t = arg;

	pm_wakeup_event(&t->client->dev, 500);
	tcpci_irq(t->tcpci);
	if (t->manage_charger && !READ_ONCE(t->closed) && !READ_ONCE(t->usb_attached))
		mod_delayed_work(system_freezable_wq, &t->chg_work, msecs_to_jiffies(200));
	return IRQ_HANDLED;
}

static int mt6360_alert_mask(struct regmap *map, u16 mask)
{
	__le16 val = cpu_to_le16(mask);

	return regmap_raw_write(map, TCPC_ALERT_MASK, &val, sizeof(val));
}

/* MT6360 vendor registers from tcpc_mt6360.c. Leave standard ROLE_CTRL,
 * LOOK4CONNECTION, CC debounce states and PD transactions to TCPCI/TCPM.
 */
static int mt6360_pd_init(struct tcpci *port, struct tcpci_data *data)
{
	static const struct reg_sequence settings[] = {
		{ TCPC_ROLE_CTRL, 0x0a }, /* Rd/Rd */
		{ 0xa1, 10 }, /* 26.7 us per step */
		{ 0xa2, 4 }, /* 76.8 ms toggle period */
		{ 0x80, 0x70 }, { 0x81, 0x3a }, { 0x82, 0x82 }, /* BMC PHY */
		{ 0x86, 0x36 }, { 0xca, 0x60 }, { 0xcb, 0x3c }, { 0xce, 0xe8 },
		{ 0x8c, 0x41 }, /* VCONN current limit */
		{ 0xda, 0x0a }, /* HILOCCFILTER 250 us */
		{ 0x8f, 0x7a }, /* shipping mode off, auto-idle */
	};
	struct k10a_torch *t = container_of(data, struct k10a_torch, tcpc);
	struct regmap *map = data->regmap;
	__le16 duty = cpu_to_le16(330); /* dcSRC = 330/1024 */
	int ret;

	WRITE_ONCE(t->pd_ready, false);
	ret = regmap_multi_reg_write(map, settings, ARRAY_SIZE(settings));
	if (!ret)
		ret = regmap_raw_write(map, 0xa3, &duty, sizeof(duty));
	if (!ret)
		ret = regmap_update_bits(map, 0xcf, BIT(7), BIT(7)); /* VSYS UV */
	if (!ret)
		ret = regmap_update_bits(map, 0xec, BIT(6), BIT(6)); /* Rp one-shot */
	if (!ret && READ_ONCE(t->irq_live))
		ret = mt6360_alert_mask(map, MT6360_ALERTS);
	WRITE_ONCE(t->pd_ready, !ret);
	return ret;
}

static int mt6360_start_drp(struct tcpci *port, struct tcpci_data *data,
			     enum typec_cc_status cc)
{
	/* tcpci_set_polarity writes the whole TCPC_CTRL on each attachment. */
	return regmap_update_bits(data->regmap, TCPC_TCPC_CTRL,
				  TCPC_TCPC_CTRL_EN_LK4CONN_ALRT,
				  TCPC_TCPC_CTRL_EN_LK4CONN_ALRT);
}

static int mt6360_pd_probe(struct k10a_torch *t, struct fwnode_handle *connector)
{
	static const struct regmap_config config = {
		.reg_bits = 8, .val_bits = 8, .max_register = 0xff,
	};
	struct device *dev = &t->client->dev;
	struct i2c_client *pd;
	struct regmap *map;
	__le16 id;
	int ret;

	t->role_sw = fwnode_usb_role_switch_get(connector);
	if (IS_ERR_OR_NULL(t->role_sw))
		return t->role_sw ? PTR_ERR(t->role_sw) : -ENODEV;
	if (t->client->irq <= 0)
		return -EINVAL;

	pd = devm_i2c_new_dummy_device(dev, t->client->adapter, 0x4e);
	if (IS_ERR(pd))
		return PTR_ERR(pd);
	map = devm_regmap_init_i2c(pd, &config);
	if (IS_ERR(map))
		return PTR_ERR(map);
	ret = regmap_raw_read(map, TCPC_VENDOR_ID, &id, sizeof(id));
	if (ret || le16_to_cpu(id) != 0x29cf)
		return ret ?: -ENODEV;
	ret = regmap_raw_read(map, TCPC_PRODUCT_ID, &id, sizeof(id));
	if (ret || le16_to_cpu(id) != 0x6360)
		return ret ?: -ENODEV;

	t->tcpc.regmap = map;
	t->tcpc.init = mt6360_pd_init;
	t->tcpc.set_vbus = mt6360_set_vbus;
	t->tcpc.start_drp_toggling = mt6360_start_drp;
	ret = regmap_write(map, 0xa0, 1); /* reset TCPC only */
	if (ret)
		return ret;
	usleep_range(1000, 2000);
	ret = mt6360_alert_mask(map, 0);
	if (ret)
		return ret;
	/* TCPM owns the DRP/DRD typec_port, .pr_set/.dr_set and role switch.
	 * Never create a second synthetic partner from charger status.
	 */
	t->tcpci = tcpci_register_port(dev, &t->tcpc);
	if (IS_ERR(t->tcpci))
		return PTR_ERR(t->tcpci);
	/* tcpm_init() does not propagate controller init errors. */
	if (!READ_ONCE(t->pd_ready))
		return -EIO;
	ret = devm_request_threaded_irq(dev, t->client->irq, NULL, mt6360_pd_irq,
					IRQF_ONESHOT, "chopin-mt6360-pd", t);
	if (ret)
		return ret;
	WRITE_ONCE(t->irq_live, true);
	return mt6360_alert_mask(map, MT6360_ALERTS);
}

static void chg_sync_extcon(struct k10a_torch *t, bool attached)
{
	bool host = t->role_sw && usb_role_switch_get_role(t->role_sw) == USB_ROLE_HOST;
	bool connected = attached || t->sourcing;
	unsigned int cable = host ? EXTCON_USB_HOST : EXTCON_USB;

	if (!t->edev || (t->usb_host == host &&
			 extcon_get_state(t->edev, cable) == connected))
		return;
	extcon_set_state_sync(t->edev, host ? EXTCON_USB : EXTCON_USB_HOST, false);
	extcon_set_state_sync(t->edev, cable, connected);
	t->usb_host = host;
}

/* The fixed PDO selector maximizes matched power. TCPM reports APDO
 * bounds only while ONLINE=2, and accepts CURRENT_NOW, not CURRENT_MAX.
 */
struct contract {
	int online, type, mv, max_mv, min_mv, ma, max_ma;
};

static int pd_read(struct power_supply *psy, struct contract *pd)
{
	static const enum power_supply_property props[] = {
		POWER_SUPPLY_PROP_ONLINE, POWER_SUPPLY_PROP_USB_TYPE,
		POWER_SUPPLY_PROP_VOLTAGE_NOW, POWER_SUPPLY_PROP_VOLTAGE_MAX,
		POWER_SUPPLY_PROP_VOLTAGE_MIN, POWER_SUPPLY_PROP_CURRENT_NOW,
		POWER_SUPPLY_PROP_CURRENT_MAX,
	};
	int *fields[] = { &pd->online, &pd->type, &pd->mv, &pd->max_mv,
			  &pd->min_mv, &pd->ma, &pd->max_ma };
	union power_supply_propval v;
	int i, ret;

	if (!psy)
		return -ENODEV;
	for (i = 0; i < ARRAY_SIZE(props); i++) {
		ret = power_supply_get_property(psy, props[i], &v);
		if (ret || v.intval < 0)
			return ret ?: -ERANGE;
		*fields[i] = i < 2 ? v.intval : v.intval / 1000;
	}
	return 0;
}

static int pd_write(struct k10a_torch *t, struct power_supply *psy,
		    enum power_supply_property prop, int value)
{
	union power_supply_propval v = { .intval = value };
	int ret;

	/* TCPM waits for PS_RDY and can reenter mt6360_set_vbus(). */
	lockdep_assert_held(&t->lock);
	if (!psy)
		return -ENODEV;
	mutex_unlock(&t->lock);
	ret = power_supply_set_property(psy, prop, &v);
	mutex_lock(&t->lock);
	return ret;
}

static u8 mivr_code(int mv)
{
	return ((clamp(mv, 3900, 13400) - 3900) / 100) << 1;
}

static u8 aicr_code(int ma)
{
	return ((clamp(ma, 100, 3250) - 100) / 50) << 2;
}

static u8 ichg_code(int ma)
{
	return ((clamp(ma, 100, 5000) - 100) / 100) << 2;
}

static u8 cv_code(int mv)
{
	return ((clamp(mv, 3900, 4450) - 3900) / 10) << 1;
}

/* Check the physical switch state even after an acknowledged I2C write. */
static int chg_switch(struct i2c_client *c, u8 reg, u8 mask, u8 bits)
{
	int ret = fled_update_bits(c, reg, mask, bits);

	if (!ret)
		ret = i2c_smbus_read_byte_data(c, reg);
	return ret < 0 ? ret : ((ret & mask) == bits ? 0 : -EIO);
}

static int chg_stop(struct k10a_torch *t, bool hz)
{
	int ret, off, high_z = 0;

	lockdep_assert_held(&t->lock);
	t->pps = PPS_IDLE;
	ret = chopin_cp_control(0, 0, false, false, NULL, NULL);
	off = chg_switch(t->client, CHG_CTRL2, CHG_EN, 0);
	if (hz || (!t->sourcing && !t->stop_boost))
		high_z = chg_switch(t->client, CHG_CTRL1, HZ_EN, hz ? HZ_EN : 0);
	t->stop_pending = ret || off || high_z;
	return ret ?: off ?: high_z;
}

static int buck_set(struct k10a_torch *t, int input, int charge, int cv, int mivr)
{
	struct i2c_client *c = t->client;
	int ret;

	if (t->inhibit || t->sourcing || t->stop_boost || !t->sink_enabled || t->stop_pending)
		return -EBUSY;
	ret = fled_update_bits(c, CHG_CTRL3, 0xfd, aicr_code(input));
	if (!ret)
		ret = fled_update_bits(c, CHG_CTRL6, 0xfe, mivr_code(mivr));
	if (!ret)
		ret = fled_update_bits(c, CHG_CTRL4, 0xfe, cv_code(cv));
	if (!ret)
		ret = fled_update_bits(c, CHG_CTRL7, 0xfc, ichg_code(charge));
	if (!ret)
		ret = chg_switch(c, CHG_CTRL1, HZ_EN, 0);
	if (!ret)
		ret = chg_switch(c, CHG_CTRL2, 0x0c | CHG_EN, 8 | !!charge);
	return ret;
}

static int suspend_input(void *data, bool stop)
{
	struct k10a_torch *t = data;
	int ret = 0;

	guard(mutex)(&t->lock);
	if (t->closed)
		return -ENODEV;
	WRITE_ONCE(t->inhibit, stop);
	if (stop) {
		ret = chg_stop(t, true);
		if (chopin_hvdcp(false))
			ret = -EIO;
	}
	mod_delayed_work(system_freezable_wq, &t->chg_work, 0);
	power_supply_changed(t->ac_psy);
	power_supply_changed(t->usb_psy);
	return ret;
}

#define PPS_STEP_MV 20
#define PPS_MAX_MV 11000
#define UNVERIFIED_FCC_MA 4800

static bool pps_eligible(int mv, int soc, int temp, bool running)
{
#ifndef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
	if (temp < 100 || temp > 440)
		return false;
#else
	(void)temp;
#endif
	return mv >= 3500 && mv <= (running ? 4449 : 4380) && soc >= 0 && soc < 85;
}

static bool pps_capable(const struct contract *pd)
{
	return pd->type == POWER_SUPPLY_USB_TYPE_PD_PPS ||
	       pd->type == POWER_SUPPLY_USB_TYPE_PD_PPS_SPR_AVS;
}

static int pps_next_mv(int mv, int vbat, int ibat, int ibus, int limit, int fcc_ma)
{
	int step_down = max(1000, fcc_ma - 150);
	int step_up = max(800, fcc_ma - 300);

	if (ibat > fcc_ma || ibus > limit || ibat < 0 || ibus < 0 ||
	    vbat >= 4450 || (vbat >= 4390 && ibat < 1500))
		return 0;
	if (vbat >= 4430 || ibat >= step_down || ibus >= limit - 50)
		return mv - PPS_STEP_MV;
	if (vbat < 4420 && ibat < step_up && ibus < limit - 150)
		return mv + PPS_STEP_MV;
	return mv;
}

/* One settling interval between contract changes and physical enable.
 * There is no Xiaomi adapter authentication in TCPM. Respect the stock
 * non-verified battery current cap even with a 5 A e-marked cable.
 */
static int pps_tick(struct k10a_torch *t, struct power_supply *psy,
		    struct contract *pd, int vbat, int ma, int fcc_ma)
{
	int ibat, ibus, target, ret;
	int desired_pps_ma;
	bool start;

	desired_pps_ma = min(pd->max_ma, fcc_ma / 2);
	if (desired_pps_ma < 1000)
		return -EINVAL;
	if (t->pps == PPS_IDLE) {
		if (pd->online != 1 || chg_stop(t, false) ||
		    buck_set(t, 100, 0, 4450, 4400))
			return -EIO;
		t->pps = PPS_REQUEST;
		t->release_pps = true;
		ret = pd_write(t, psy, POWER_SUPPLY_PROP_ONLINE, 2);
		if (ret || t->closed || t->pps != PPS_REQUEST || pd_read(psy, pd))
			return -EIO;
	}
	if (!pps_capable(pd) || pd->online != 2 || pd->max_mv < 9000 ||
	    pd->max_ma < 2000 || pd->min_mv < 0)
		return -EINVAL;
	if (t->pps == PPS_REQUEST) {
		t->pps_mv = (2 * vbat + 300) / PPS_STEP_MV * PPS_STEP_MV;
		if (t->pps_mv < pd->min_mv || t->pps_mv > pd->max_mv)
			return -ERANGE;
		/* Split the load on 3 A and larger APDOs. */
		t->dual = pd->max_ma >= 3000;
		t->pps_ma = min(pd->max_ma, fcc_ma / 2);
		ret = pd_write(t, psy, POWER_SUPPLY_PROP_CURRENT_NOW, t->pps_ma * 1000);
		if (ret || t->pps != PPS_REQUEST)
			return -EIO;
		ret = pd_write(t, psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, t->pps_mv * 1000);
		if (ret || t->pps != PPS_REQUEST)
			return -EIO;
		t->pps = PPS_SETTLE;
		return 0;
	}
	if (chg_switch(t->client, CHG_CTRL2, CHG_EN, 0))
		return -EIO;
	if (pd->mv != t->pps_mv || pd->ma != t->pps_ma || pd->max_ma < t->pps_ma ||
	    pd->mv > min(pd->max_mv, PPS_MAX_MV) || pd->mv < pd->min_mv ||
	    ma > max(fcc_ma, t->pps_ma * 2) || (t->pps == PPS_RUN && ma < 0))
		return -ERANGE;
	start = t->pps == PPS_SETTLE;
	/* If thermal limit tightened before pump startup, lower contract and settle first */
	if (start && t->pps_ma > desired_pps_ma) {
		t->pps_ma = desired_pps_ma;
		ret = pd_write(t, psy, POWER_SUPPLY_PROP_CURRENT_NOW, t->pps_ma * 1000);
		if (ret || t->closed || t->pps != PPS_SETTLE)
			return -EIO;
		return 0;
	}
	ret = chopin_cp_control(pd->mv, vbat, t->dual, start, &ibus, &ibat);
	if (ret)
		return ret;
	if (start) {
		t->pps = PPS_RUN;
		return 0;
	}
	target = pps_next_mv(pd->mv, vbat, max(ma, ibat), ibus, t->pps_ma, fcc_ma);
	if (!target || target < max(pd->min_mv, 2 * vbat) ||
	    target > min(pd->max_mv, PPS_MAX_MV) || target > 2 * vbat + 800)
		return -ERANGE;
	/* Re-negotiate lower PPS current after full RUN safety/taper checks */
	if (t->pps_ma > desired_pps_ma) {
		t->pps_ma = desired_pps_ma;
		ret = pd_write(t, psy, POWER_SUPPLY_PROP_CURRENT_NOW, t->pps_ma * 1000);
		if (ret || t->closed || t->pps != PPS_RUN)
			return -EIO;
		return 0;
	}
	/* Refresh a stationary contract as well, well within tPPSRequest. */
	if (target == pd->mv && time_before(jiffies, t->refresh_pps))
		return 0;
	ret = pd_write(t, psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, target * 1000);
	if (ret || t->pps != PPS_RUN)
		return -EIO;
	t->pps_mv = target;
	t->refresh_pps = jiffies + 5 * HZ;
	return 0;
}

static void chg_report(struct k10a_torch *t, bool attached, int type, int mv, int ma, bool qc)
{
	bool ac = attached && type != POWER_SUPPLY_USB_TYPE_SDP &&
		  type != POWER_SUPPLY_USB_TYPE_CDP && type != POWER_SUPPLY_USB_TYPE_UNKNOWN;
	bool changed = t->usb_attached != attached || t->usb_type != type ||
		       t->source_mv != mv || t->source_ma != ma || t->qc != qc;

	WRITE_ONCE(t->usb_attached, attached);
	WRITE_ONCE(t->ac_online, ac);
	WRITE_ONCE(t->usb_type, type);
	WRITE_ONCE(t->source_mv, mv);
	WRITE_ONCE(t->source_ma, ma);
	WRITE_ONCE(t->qc, qc);
	chg_sync_extcon(t, attached);
	if (changed) {
		power_supply_changed(t->ac_psy);
		power_supply_changed(t->usb_psy);
	}
}

extern int chopin_battery_charge_limit(void);

static void chg_apply_policy(struct k10a_torch *t, struct power_supply *psy)
{
	struct contract pd = {};
	int fod, usb, port, vbat, batt_ma, soc, temp, qc = 0, status;
	int type = POWER_SUPPLY_USB_TYPE_UNKNOWN, mv = 5000, ma = 500;
	int input, charge, cv = 4450;
	bool attached, valid, fixed, pps, allow_qc;

	fod = i2c_smbus_read_byte_data(t->client, FOD_STAT);
	usb = i2c_smbus_read_byte_data(t->client, USB_STATUS);
	status = i2c_smbus_read_byte_data(t->client, CHG_STAT);
	attached = fod >= 0 && (fod & BIT(4)) && !t->sourcing && !t->stop_boost;
	port = usb < 0 ? 0 : (usb >> 4) & 7;
	if (!attached && fod >= 0) {
		t->blocked = false;
		t->qc_after = 0;
	}
	if (attached && !t->qc_after)
		t->qc_after = jiffies + 20 * HZ;
	valid = !pd_read(psy, &pd);
	pps = valid && pps_capable(&pd);
	fixed = valid && pd.online == 1 && (pps || pd.type == POWER_SUPPLY_USB_TYPE_PD);
	if (fixed && pd.mv == pd.max_mv && (pd.mv == 5000 || pd.mv == 9000) && pd.ma >= 100) {
		type = POWER_SUPPLY_USB_TYPE_PD;
		mv = pd.mv;
		ma = min3(pd.ma, pd.max_ma, 3000);
	} else if (port == 4 || port == 6) {
		type = POWER_SUPPLY_USB_TYPE_DCP;
		ma = 2000;
	} else if (port == 5) {
		type = POWER_SUPPLY_USB_TYPE_CDP;
		ma = 1500;
	} else if (port == 2 || port == 3) {
		type = POWER_SUPPLY_USB_TYPE_SDP;
	}
	if (!attached || !t->sink_enabled || !t->pd_ready || !t->irq_live ||
	    t->inhibit || t->stop_pending || !valid || usb < 0 ||
	    status < 0 || (status >> 6) == 3 || (pd.online != 1 && pd.online != 2) ||
	    chopin_battery_sample(&vbat, &batt_ma, &soc, &temp) || vbat >= 4520 ||
	    (fixed && (type != POWER_SUPPLY_USB_TYPE_PD || ma < 100)))
		goto stop;
#ifndef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
	if (temp <= 0 || temp >= 550)
		goto stop;
#endif
	allow_qc = pd.online == 1 && pd.type == POWER_SUPPLY_USB_TYPE_C &&
		   port == 4 && time_after_eq(jiffies, t->qc_after) && temp >= 100 && temp <= 440;
	qc = chopin_hvdcp(allow_qc);
	if (qc < 0)
		goto stop;
	if (qc == 9000) {
		mv = qc;
		ma = 2000; /* QC2/3 compatibility mode, 18 W */
	}
	{
		static const int therm_ma[16] = {
			6000, 5000, 4500, 4000, 3500, 3000, 2600, 2200,
			1800, 1500, 1200, 1000,  800,  600,  500,  300,
		};
		int clim = chopin_battery_charge_limit();
		int pps_fcc = (clim > 0 && clim < 16) ?
			      min(UNVERIFIED_FCC_MA, therm_ma[clim]) :
			      UNVERIFIED_FCC_MA;

		if (clim >= 16)
			goto stop;
		if (clim >= 6)
			pps = false;
		if (pps && !t->blocked && (t->pps != PPS_IDLE || (fixed && !t->release_pps)) &&
		    pps_eligible(vbat, soc, temp, t->pps == PPS_RUN)) {
			/* The freezable worker must keep servicing the pump watchdog. */
			pm_wakeup_event(&t->client->dev, 2500);
			if (pps_tick(t, psy, &pd, vbat, batt_ma, pps_fcc)) {
				t->blocked = true;
				goto stop;
			}
			chg_report(t, true, POWER_SUPPLY_USB_TYPE_PD_PPS,
				   min(pd.max_mv, PPS_MAX_MV), min(pd.max_ma, pps_fcc), false);
			return;
		}
		if (t->release_pps || pd.online == 2 || t->pps != PPS_IDLE)
			goto stop;
		input = min(ma, 3000);
		charge = mv == 9000 ? 3500 : min(ma * 3 / 2, 3000);
		if (clim > 0 && clim < 16) {
			charge = min(charge, therm_ma[clim]);
			input = min(input, therm_ma[clim]);
		}
	}
#ifndef CHOPIN_UNSAFE_NO_THERMAL_LIMIT
	if (temp >= 450 || temp < 100) {
		input = min(input, 1000);
		charge = min(charge, 1000);
		cv = 4250;
	}
#endif
	if (buck_set(t, input, charge, cv, max(4400, mv - 800)))
		goto stop;
	chg_report(t, true, type, mv, ma, qc == 9000);
	return;
stop:
	if (attached && t->pps != PPS_IDLE && !t->inhibit)
		t->blocked = true;
	if (chg_stop(t, t->inhibit))
		dev_err_ratelimited(&t->client->dev, "charger shutdown unconfirmed\n");
	chopin_hvdcp(false);
	if (t->release_pps || pd.online == 2) {
		t->release_pps = !!pd_write(t, psy, POWER_SUPPLY_PROP_ONLINE, 1);
		/* Re-read the fixed contract and battery before restoring the buck. */
		if (!t->closed && !t->release_pps)
			mod_delayed_work(system_freezable_wq, &t->chg_work, 0);
	}
	chg_report(t, attached, attached ? type : POWER_SUPPLY_USB_TYPE_UNKNOWN,
		   attached ? mv : 0, attached ? ma : 0, false);
}

static void chg_poll_work(struct work_struct *work)
{
	struct k10a_torch *t = container_of(to_delayed_work(work), struct k10a_torch, chg_work);
	struct power_supply *psy = power_supply_get_by_name(t->pd_name);

	mutex_lock(&t->lock);
	if (!t->closed) {
		chg_apply_policy(t, psy);
		if (!t->closed)
			queue_delayed_work(system_freezable_wq, &t->chg_work,
					   t->usb_attached || t->stop_pending || t->release_pps ?
					   msecs_to_jiffies(500) : 3 * HZ);
	}
	mutex_unlock(&t->lock);
	if (psy)
		power_supply_put(psy);
}

static void torch_quiesce(void *data)
{
	struct k10a_torch *t = data;

	mutex_lock(&t->lock);
	if (t->closed) {
		mutex_unlock(&t->lock);
		return;
	}
	WRITE_ONCE(t->closed, true);
	mt6360_boost_off(t);
	if (t->manage_charger) {
		chg_stop(t, t->inhibit);
		chopin_hvdcp(false);
		fled_all_off(t);
	}
	mutex_unlock(&t->lock);
	if (t->bound)
		chopin_charge_bind(NULL, NULL);
	cancel_delayed_work_sync(&t->chg_work);
	if (t->release_pps) {
		struct power_supply *psy = power_supply_get_by_name(t->pd_name);

		mutex_lock(&t->lock);
		t->release_pps = !!pd_write(t, psy, POWER_SUPPLY_PROP_ONLINE, 1);
		mutex_unlock(&t->lock);
		if (psy)
			power_supply_put(psy);
	}
	if (t->irq_live) {
		disable_irq(t->client->irq);
		WRITE_ONCE(t->irq_live, false);
	}
	cancel_delayed_work_sync(&t->otg_check);
	/* Drain work raced in by the final threaded IRQ. */
	cancel_delayed_work_sync(&t->chg_work);
	/* Leave a conservative buck profile only with confirmed sink power.
	 * Never clear a Health inhibit or override a failed pump shutdown.
	 */
	if (t->manage_charger && !t->release_pps && !t->inhibit) {
		int mv, ma, soc, temp, fod;

		mutex_lock(&t->lock);
		fod = i2c_smbus_read_byte_data(t->client, FOD_STAT);
		if (t->sink_enabled && fod >= 0 && (fod & BIT(4)) &&
		    !chopin_battery_sample(&mv, &ma, &soc, &temp) &&
		    mv < 4200 && temp >= 100 && temp <= 440 &&
		    buck_set(t, 500, 500, 4200, 4400))
			chg_stop(t, false);
		mutex_unlock(&t->lock);
	}
	/* TCPM reset calls set_vbus(), so do not hold the PMU mutex. */
	if (!IS_ERR_OR_NULL(t->tcpci))
		tcpci_unregister_port(t->tcpci);
	if (t->tcpc.regmap) {
		mt6360_alert_mask(t->tcpc.regmap, 0);
		regmap_write(t->tcpc.regmap, TCPC_ROLE_CTRL, 0x0a);
	}
	usb_role_switch_put(t->role_sw);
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

static void chopin_pmu_put_psy_parent(void *data)
{
	put_device(data);
}

static void chopin_pmu_unreg_psy(void *data)
{
	power_supply_unregister(data);
}

static struct device *chopin_pmu_psy_parent(struct device *fallback)
{
	struct device_node *np = of_find_node_by_path("/battery");
	struct platform_device *pdev;

	if (!np)
		return fallback;
	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev)
		return fallback;
	if (devm_add_action_or_reset(fallback, chopin_pmu_put_psy_parent, &pdev->dev))
		return fallback;
	return &pdev->dev;
}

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
	struct fwnode_handle *connector __free(fwnode_handle) =
		device_get_named_child_node(&client->dev, "connector");
	struct k10a_torch *t;
	bool manage = device_property_read_bool(&client->dev, "xiaomi,k10a-low-torch");
	int i, ret;

	BUILD_BUG_ON(sizeof(struct fl_user_arg) != 12);
	if (client->addr != 0x34 ||
	    !i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_READ_BYTE_DATA))
		return -ENODEV;
	if (!manage && !connector)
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
	t->manage_charger = !!connector;
	i2c_set_clientdata(client, t);
	if (connector) {
		struct power_supply_config ac_cfg = { .drv_data = t, .attr_grp = source_groups };
		struct device *psy_parent = chopin_pmu_psy_parent(&client->dev);

		t->pd_name = devm_kasprintf(&client->dev, GFP_KERNEL,
					    "tcpm-source-psy-%s", dev_name(&client->dev));
		if (!t->pd_name)
			return -ENOMEM;
		t->usb_psy = power_supply_register(psy_parent, &usb_desc, &ac_cfg);
		if (IS_ERR(t->usb_psy))
			return PTR_ERR(t->usb_psy);
		ret = devm_add_action_or_reset(&client->dev, chopin_pmu_unreg_psy, t->usb_psy);
		if (ret)
			return ret;

		t->ac_psy = power_supply_register(psy_parent, &ac_desc, &ac_cfg);
		if (IS_ERR(t->ac_psy))
			return PTR_ERR(t->ac_psy);
		ret = devm_add_action_or_reset(&client->dev, chopin_pmu_unreg_psy, t->ac_psy);
		if (ret)
			return ret;
		t->edev = devm_extcon_dev_allocate(&client->dev, chopin_extcon_cables);
		if (!IS_ERR(t->edev) && devm_extcon_dev_register(&client->dev, t->edev))
			t->edev = NULL;
		else if (IS_ERR(t->edev))
			t->edev = NULL;
	}
	/* Install cleanup last so no IRQ, TCPM callback or poll can outlive
	 * its I2C client, power supply or extcon device.
	 */
	INIT_DELAYED_WORK(&t->chg_work, chg_poll_work);
	INIT_DELAYED_WORK(&t->otg_check, mt6360_otg_check);
	mutex_lock(&t->lock);
	ret = mt6360_boost_off(t);
	/* 10.5 V VIN OVP covers 9 V fixed and the 2*VBAT+800 mV ceiling. */
	if (!ret && connector)
		ret = chg_switch(client, 0x61, GENMASK(6, 5), 2 << 5);
	if (!ret && connector)
		ret = chg_stop(t, false);
	mutex_unlock(&t->lock);
	if (!ret && connector)
		ret = mt6360_pd_probe(t, connector);
	if (ret) {
		torch_quiesce(t);
		return dev_err_probe(&client->dev, ret, "MT6360 Type-C setup failed\n");
	}
	ret = devm_add_action_or_reset(&client->dev, torch_quiesce, t);
	if (ret)
		return ret;
	if (t->manage_charger) {
		ret = chopin_charge_bind(suspend_input, t);
		if (ret)
			return ret;
		t->bound = true;
		queue_delayed_work(system_freezable_wq, &t->chg_work, HZ);
	}
	if (!manage)
		return 0;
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
MODULE_DESCRIPTION("Chopin MT6360 PMU, USB Type-C and dual-channel torch/strobe driver");
MODULE_LICENSE("GPL");
