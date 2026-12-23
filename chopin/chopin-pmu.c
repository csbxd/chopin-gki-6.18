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
#include <linux/usb/pd.h>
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
	u32 pps_seq;
	enum { JEITA_INIT, JEITA_OFF_COLD, JEITA_SUBZERO, JEITA_0, JEITA_5,
	       JEITA_10, JEITA_NORMAL, JEITA_WARM, JEITA_OFF_HOT } jeita;
	bool pps_jeita_stop, low_ibus_single, taper_done;
	u16 poll_ms;
	int taper_ma, subzero_ma;
	u8 taper_step, low_ibus_ticks, taper_ticks;
	unsigned long refresh_pps, qc_after;
	u8 duty[2];
	u8 active_mask;
	bool strobe_active;
	u16 timeout_ms[2];
	u32 flash_opens, flash_users, flash_ioctls;
	bool manage_charger;
	bool closed, flash_registered;
	/* Xiaomi 67W PD_ADAPTER / UVDM authentication state */
	struct class *adapter_class;
	struct device *adapter_dev;
	struct mutex uvdm_lock;
	u16 adapter_svid;
	u16 adapter_id;
	int uvdm_state;
	u32 uvdm_ta_version;
	int uvdm_ta_temp;
	int uvdm_ta_voltage;
	u32 uvdm_digest[4];
	bool verify_process;
	bool pd_verified, auth_reply_read;
	u32 verified_seq;
	u8 caps_attempts_left;
	bool caps_refresh_pending;
	unsigned long caps_deadline;
	u32 pd_session_seq;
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

extern int chopin_charge_bind(int (*suspend)(void *, bool), void *data,
		       struct delayed_work *policy);
extern int chopin_cp_control(int mv, int vbat, bool dual, bool start, int max_ibat,
		       int *ibus, int *ibat, int *min_ibus, bool *reduce);

struct chopin_tcpm_pd_info {
	bool attached;
	bool pd_ready;
	bool is_sink;
	bool uvdm_connected;
	u8 nr_source_caps;
	u32 source_caps[7];
	u16 partner_vid;
	u16 partner_pid;
	u32 session_seq;
};

extern bool chopin_battery_authenticated(void);
extern int chopin_pump_ibus_threshold(void);
extern int chopin_battery_charge_limit(void);
extern u32 chopin_tcpm_session(void);
extern int chopin_tcpm_get_info(struct chopin_tcpm_pd_info *info);
extern int chopin_tcpm_get_source_cap_ext(u16 *vid, u16 *pid);
extern int chopin_tcpm_send_uvdm(u32 hdr, const u32 *data, int cnt, u32 *resp,
			  int *resp_cnt, u32 seq);
extern void chopin_tcpm_revoke_pps(u32 seq);
extern int chopin_tcpm_request_source_caps(u32 seq, bool mi_adapter);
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
/* Stock adapter class reports the advertised APDO tier separately
 * from the negotiated voltage/current and actual pump activity.
 */
static unsigned int chopin_adapter_apdo_watts(struct k10a_torch *t)
{
	struct chopin_tcpm_pd_info info;
	unsigned int mw = 0, i;

	if (!READ_ONCE(t->usb_attached) || chopin_tcpm_get_info(&info) ||
	    !info.attached || !info.is_sink || !info.pd_ready)
		return 0;
	for (i = 0; i < info.nr_source_caps; i++) {
		u32 pdo = info.source_caps[i];
		unsigned int mv, ma;

		if (pdo_type(pdo) != PDO_TYPE_APDO || pdo_apdo_type(pdo) != APDO_TYPE_PPS)
			continue;
		mv = pdo_pps_apdo_max_voltage(pdo);
		ma = pdo_pps_apdo_max_current(pdo);
		mw = max(mw, mv * ma / 1000);
	}
	return info.session_seq == chopin_tcpm_session() ? mw / 1000 : 0;
}

static ssize_t apdo_max_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = power_supply_get_drvdata(dev_get_drvdata(dev));
	unsigned int w = chopin_adapter_apdo_watts(t);

	/* Preserve the vendor UI's class numbers. No control decisions use these. */
	if (w >= 60 && w != 65)
		w = 67;
	else if (w >= 55 && w < 60)
		w = 55;
	else if (w >= 50 && w < 55)
		w = 50;
	return sysfs_emit(buf, "%u\n", w);
}
static DEVICE_ATTR_RO(apdo_max);

static ssize_t quick_charge_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = power_supply_get_drvdata(dev_get_drvdata(dev));
	struct power_supply *bat;
	union power_supply_propval status, temp;
	int qtype = 0;

	bat = power_supply_get_by_name("battery");
	if (!bat)
		return -ENODATA;
	if (!power_supply_get_property(bat, POWER_SUPPLY_PROP_STATUS, &status) &&
	    !power_supply_get_property(bat, POWER_SUPPLY_PROP_TEMP, &temp) &&
	    status.intval != POWER_SUPPLY_STATUS_DISCHARGING && temp.intval <= 580 &&
	    READ_ONCE(t->usb_attached) && !READ_ONCE(t->inhibit)) {
		switch (READ_ONCE(t->usb_type)) {
		case POWER_SUPPLY_USB_TYPE_PD_PPS:
		case POWER_SUPPLY_USB_TYPE_PD:
			qtype = 1;
			if (smp_load_acquire(&t->pd_verified) &&
			    READ_ONCE(t->verified_seq) == chopin_tcpm_session())
				qtype = chopin_adapter_apdo_watts(t) >= 50 ? 4 : 3;
			break;
		case POWER_SUPPLY_USB_TYPE_DCP:
			qtype = READ_ONCE(t->qc) ? 1 : 0;
			break;
		default:
			break;
		}
	}
	power_supply_put(bat);
	return sysfs_emit(buf, "%d\n", qtype);
}
static DEVICE_ATTR_RO(quick_charge_type);

static ssize_t pd_active_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = power_supply_get_drvdata(dev_get_drvdata(dev));
	enum power_supply_usb_type ut = READ_ONCE(t->usb_type);
	int active = (ut == POWER_SUPPLY_USB_TYPE_PD_PPS) ? 2 :
		     (ut == POWER_SUPPLY_USB_TYPE_PD) ? 1 : 0;

	if (active == 1 && chopin_adapter_apdo_watts(t))
		active = 2;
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

	if (pt == 2 && chopin_adapter_apdo_watts(t))
		pt = 3;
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

enum chopin_uvdm_cmd {
	CHOPIN_UVDM_DISCONNECT = 0,
	CHOPIN_UVDM_CHARGER_VERSION = 1,
	CHOPIN_UVDM_CHARGER_VOLTAGE = 2,
	CHOPIN_UVDM_CHARGER_TEMP = 3,
	CHOPIN_UVDM_SESSION_SEED = 4,
	CHOPIN_UVDM_AUTHENTICATION = 5,
	CHOPIN_UVDM_VERIFIED = 6,
	CHOPIN_UVDM_REMOVE_COMPENSATION = 7,
	CHOPIN_UVDM_CONNECT = 8,
	CHOPIN_UVDM_NAN_ACK = 9,
};

#define CHOPIN_MI_SVID		0x2717U
#define CHOPIN_UVDM_HDR(svid, cmd0, cmd1) \
	((((u32)(svid)) << 16) | (((u32)(cmd0)) << 8) | ((u32)(cmd1)))

/* All writers run under uvdm_lock. Epoch changes also invalidate the
 * lockless policy snapshot immediately, before the next poll clears it.
 */
static bool chopin_adapter_sync_locked(struct k10a_torch *t)
{
	u32 seq;

	lockdep_assert_held(&t->uvdm_lock);
	seq = chopin_tcpm_session();
	if (seq == t->pd_session_seq)
		return false;
	WRITE_ONCE(t->pd_verified, false);
	WRITE_ONCE(t->verify_process, false);
	t->auth_reply_read = false;
	t->caps_attempts_left = 0;
	WRITE_ONCE(t->caps_refresh_pending, false);
	t->adapter_svid = 0;
	t->adapter_id = 0;
	t->uvdm_state = CHOPIN_UVDM_DISCONNECT;
	memset(t->uvdm_digest, 0, sizeof(t->uvdm_digest));
	WRITE_ONCE(t->pd_session_seq, seq);
	return true;
}

static bool chopin_adapter_verified(struct k10a_torch *t)
{
	guard(mutex)(&t->uvdm_lock);
	chopin_adapter_sync_locked(t);
	return t->pd_verified;
}

static ssize_t chopin_adapter_result(struct k10a_torch *t, const char *buf, size_t count)
{
	u32 seq = chopin_tcpm_session();
	struct chopin_tcpm_pd_info info;
	int val, ret;
	bool refresh;

	ret = kstrtoint(buf, 10, &val);
	mutex_lock(&t->uvdm_lock);
	chopin_adapter_sync_locked(t);
	refresh = !t->pd_verified;
	if (ret || (val != 0 && val != 1)) {
		val = 0;
		ret = -EINVAL;
	} else if (val && (seq != t->pd_session_seq || !t->auth_reply_read ||
			   chopin_tcpm_get_info(&info) || !info.is_sink || !info.attached ||
			   info.session_seq != seq || chopin_tcpm_session() != seq)) {
		val = 0;
		ret = -ESTALE;
	}
	if (!val) {
		WRITE_ONCE(t->pd_verified, false);
		chopin_tcpm_revoke_pps(t->pd_session_seq);
		t->auth_reply_read = false;
		t->caps_attempts_left = 0;
		WRITE_ONCE(t->caps_refresh_pending, false);
	} else if (refresh) {
		t->caps_attempts_left = 3;
		t->caps_deadline = jiffies + 15 * HZ;
		/* Publish the pump gate before making the raised FCC eligible. */
		WRITE_ONCE(t->caps_refresh_pending, true);
	}
	if (val)
		WRITE_ONCE(t->verified_seq, seq);
	/* Publish the session and refresh gate before allowing the raised FCC. */
	smp_store_release(&t->pd_verified, !!val);
	mutex_unlock(&t->uvdm_lock);

	/* TCPM callbacks take t->lock. Never call TCPM with that lock held. */
	mutex_lock(&t->lock);
	if (t->closed) {
		mutex_unlock(&t->lock);
		return -ENODEV;
	}
	mod_delayed_work(system_freezable_wq, &t->chg_work, val ? msecs_to_jiffies(200) : 0);
	mutex_unlock(&t->lock);
	if (ret)
		return ret;
	return count;
}

static ssize_t pd_authentication_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = power_supply_get_drvdata(dev_get_drvdata(dev));

	return sysfs_emit(buf, "%d\n", chopin_adapter_verified(t));
}

static ssize_t pd_authentication_store(struct device *dev, struct device_attribute *attr,
				       const char *buf, size_t count)
{
	struct k10a_torch *t = power_supply_get_drvdata(dev_get_drvdata(dev));

	return chopin_adapter_result(t, buf, count);
}
static DEVICE_ATTR_RW(pd_authentication);

static DEVICE_ATTR_RO(real_type);
static struct attribute *source_attrs[] = {
	&dev_attr_real_type.attr,
	&dev_attr_quick_charge_type.attr,
	&dev_attr_pd_active.attr,
	&dev_attr_pd_type.attr,
	&dev_attr_fastcharge_mode.attr,
	&dev_attr_input_current_now.attr,
	&dev_attr_pd_authentication.attr,
	&dev_attr_apdo_max.attr,
	NULL,
};
ATTRIBUTE_GROUPS(source);

/* ========================================================================
 * Stock 4.14 Xiaomi 67W /sys/class/Charging_Adapter/pd_adapter interface
 * Used by /vendor/bin/batterysecret for Xiaomi UVDM (0x2717) auth & APDO.
 * ======================================================================== */

static void chopin_adapter_refresh_id(struct k10a_torch *t)
{
	struct chopin_tcpm_pd_info info;
	u16 vid = 0, pid = 0;

	chopin_adapter_sync_locked(t);
	if (t->adapter_svid)
		return;
	if (!chopin_tcpm_get_info(&info) && info.partner_vid &&
	    info.session_seq == t->pd_session_seq) {
		t->adapter_svid = info.partner_vid;
		t->adapter_id = info.partner_pid;
		return;
	}
	if (!chopin_tcpm_get_source_cap_ext(&vid, &pid) && vid &&
	    !chopin_adapter_sync_locked(t)) {
		t->adapter_svid = vid;
		t->adapter_id = pid;
	}
}

static ssize_t adapter_name_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "pd_adapter\n");
}
static DEVICE_ATTR(name, 0444, adapter_name_show, NULL);

static ssize_t adapter_svid_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = dev_get_drvdata(dev);
	u16 svid;

	mutex_lock(&t->uvdm_lock);
	chopin_adapter_refresh_id(t);
	svid = t->adapter_svid;
	mutex_unlock(&t->uvdm_lock);
	return sysfs_emit(buf, "%04x\n", svid);
}
static DEVICE_ATTR_RO(adapter_svid);

static ssize_t adapter_id_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = dev_get_drvdata(dev);
	u16 pid;

	mutex_lock(&t->uvdm_lock);
	chopin_adapter_refresh_id(t);
	pid = t->adapter_id;
	mutex_unlock(&t->uvdm_lock);
	return sysfs_emit(buf, "%08x\n", (u32)pid);
}
static DEVICE_ATTR_RO(adapter_id);

static ssize_t current_pr_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_tcpm_pd_info info;

	if (chopin_tcpm_get_info(&info) || !info.attached)
		return sysfs_emit(buf, "none\n");
	return sysfs_emit(buf, "%s\n", info.is_sink ? "sink" : "source");
}
static DEVICE_ATTR_RO(current_pr);

static ssize_t current_state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_tcpm_pd_info info;

	if (chopin_tcpm_get_info(&info) || !info.pd_ready)
		return sysfs_emit(buf, "UNKNOWN\n");
	return sysfs_emit(buf, "%s\n", info.is_sink ? "SNK_Ready" : "SRC_Ready");
}
static DEVICE_ATTR_RO(current_state);

static ssize_t verify_process_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = dev_get_drvdata(dev);

	guard(mutex)(&t->uvdm_lock);
	chopin_adapter_sync_locked(t);
	return sysfs_emit(buf, "%d\n", t->verify_process);
}

static ssize_t verify_process_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct k10a_torch *t = dev_get_drvdata(dev);
	int val;

	if (kstrtoint(buf, 10, &val) || (val != 0 && val != 1))
		return -EINVAL;
	mutex_lock(&t->uvdm_lock);
	chopin_adapter_sync_locked(t);
	WRITE_ONCE(t->verify_process, !!val);
	mutex_unlock(&t->uvdm_lock);
	guard(mutex)(&t->lock);
	if (!t->closed)
		mod_delayed_work(system_freezable_wq, &t->chg_work, msecs_to_jiffies(100));
	return count;
}
static DEVICE_ATTR_RW(verify_process);

static ssize_t usbpd_verifed_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", chopin_adapter_verified(dev_get_drvdata(dev)));
}

static ssize_t usbpd_verifed_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t count)
{
	return chopin_adapter_result(dev_get_drvdata(dev), buf, count);
}
static DEVICE_ATTR_RW(usbpd_verifed);

static ssize_t request_vdm_cmd_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct k10a_torch *t = dev_get_drvdata(dev);
	struct chopin_tcpm_pd_info info;
	int cmd;

	guard(mutex)(&t->uvdm_lock);
	chopin_adapter_sync_locked(t);
	/* Only publish CONNECT for this session, before the first reply. */
	if (t->uvdm_state == CHOPIN_UVDM_DISCONNECT &&
	    !chopin_tcpm_get_info(&info) && info.uvdm_connected &&
	    info.session_seq == t->pd_session_seq && !chopin_adapter_sync_locked(t))
		t->uvdm_state = CHOPIN_UVDM_CONNECT;
	cmd = t->uvdm_state;
	switch (cmd) {
	case CHOPIN_UVDM_CHARGER_VERSION:
		return sysfs_emit(buf, "%d,%x\n", cmd, t->uvdm_ta_version);
	case CHOPIN_UVDM_CHARGER_TEMP:
		return sysfs_emit(buf, "%d,%d\n", cmd, t->uvdm_ta_temp);
	case CHOPIN_UVDM_CHARGER_VOLTAGE:
		return sysfs_emit(buf, "%d,%d\n", cmd, t->uvdm_ta_voltage);
	case CHOPIN_UVDM_AUTHENTICATION:
		t->auth_reply_read = true;
		return sysfs_emit(buf, "%d,%08x%08x%08x%08x\n", cmd,
				  t->uvdm_digest[0], t->uvdm_digest[1],
				  t->uvdm_digest[2], t->uvdm_digest[3]);
	default:
		return sysfs_emit(buf, "%d,Null\n", cmd);
	}
}

static ssize_t request_vdm_cmd_store(struct device *dev, struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct k10a_torch *t = dev_get_drvdata(dev);
	char hexbuf[80] = {};
	u8 raw[32] = {};
	u32 vdos[6] = {}, resp[7] = {};
	int cmd = 0, hexlen, nbytes = 0, vdo_cnt = 0, resp_cnt = ARRAY_SIZE(resp), i, ret;
	u16 svid;
	u32 hdr;

	if (sscanf(buf, "%d,%79s", &cmd, hexbuf) < 1) {
		mutex_lock(&t->uvdm_lock);
		memset(t->uvdm_digest, 0, sizeof(t->uvdm_digest));
		t->uvdm_state = CHOPIN_UVDM_NAN_ACK;
		mutex_unlock(&t->uvdm_lock);
		return -EINVAL;
	}
	/* The shipping batterysecret daemon formats header-only queries as
	 * "%d,null". This literal is not a VDO. Never accept it in place
	 * of an authentication challenge or a verification payload.
	 */
	if ((cmd == CHOPIN_UVDM_CHARGER_VERSION ||
	     cmd == CHOPIN_UVDM_CHARGER_VOLTAGE ||
	     cmd == CHOPIN_UVDM_CHARGER_TEMP) && !strcmp(hexbuf, "null"))
		hexbuf[0] = '\0';
	hexlen = strlen(hexbuf);
	if (hexlen > 0 && (hexlen > 64 || (hexlen & 1))) {
		mutex_lock(&t->uvdm_lock);
		memset(t->uvdm_digest, 0, sizeof(t->uvdm_digest));
		t->uvdm_state = CHOPIN_UVDM_NAN_ACK;
		mutex_unlock(&t->uvdm_lock);
		return -EINVAL;
	}
	nbytes = hexlen / 2;
	if (nbytes > 0 && hex2bin(raw, hexbuf, nbytes)) {
		mutex_lock(&t->uvdm_lock);
		memset(t->uvdm_digest, 0, sizeof(t->uvdm_digest));
		t->uvdm_state = CHOPIN_UVDM_NAN_ACK;
		mutex_unlock(&t->uvdm_lock);
		return -EINVAL;
	}

	guard(mutex)(&t->uvdm_lock);
	chopin_adapter_sync_locked(t);
	chopin_adapter_refresh_id(t);
	svid = t->adapter_svid ?: CHOPIN_MI_SVID;
	if (svid != CHOPIN_MI_SVID)
		return -ENODEV;
	if (cmd == CHOPIN_UVDM_SESSION_SEED || cmd == CHOPIN_UVDM_AUTHENTICATION) {
		t->auth_reply_read = false;
		WRITE_ONCE(t->pd_verified, false);
		chopin_tcpm_revoke_pps(t->pd_session_seq);
		mutex_lock(&t->lock);
		if (!t->closed && t->pps != PPS_IDLE)
			mod_delayed_work(system_freezable_wq, &t->chg_work, 0);
		mutex_unlock(&t->lock);
		t->caps_attempts_left = 0;
		WRITE_ONCE(t->caps_refresh_pending, false);
	}
	hdr = CHOPIN_UVDM_HDR(svid, 0x1, cmd);

	switch (cmd) {
	case CHOPIN_UVDM_CHARGER_VERSION:
	case CHOPIN_UVDM_CHARGER_TEMP:
	case CHOPIN_UVDM_CHARGER_VOLTAGE:
		vdo_cnt = 0;
		break;
	case CHOPIN_UVDM_VERIFIED:
	case CHOPIN_UVDM_REMOVE_COMPENSATION:
		if (nbytes < 1) {
			memset(t->uvdm_digest, 0, sizeof(t->uvdm_digest));
			t->uvdm_state = CHOPIN_UVDM_NAN_ACK;
			return -EINVAL;
		}
		vdos[0] = ((u32)raw[3] << 24) | ((u32)raw[2] << 16) |
			  ((u32)raw[1] << 8) | raw[0];
		vdo_cnt = 1;
		break;
	case CHOPIN_UVDM_SESSION_SEED:
	case CHOPIN_UVDM_AUTHENTICATION:
		if (nbytes < 16) {
			memset(t->uvdm_digest, 0, sizeof(t->uvdm_digest));
			t->uvdm_state = CHOPIN_UVDM_NAN_ACK;
			return -EINVAL;
		}
		/* Match stock mtk_pd_adapter.c charToint + usbpd_sha256_bitswap32 (big-endian u32) */
		for (i = 0; i < 4; i++)
			vdos[i] = ((u32)raw[i * 4] << 24) | ((u32)raw[i * 4 + 1] << 16) |
				  ((u32)raw[i * 4 + 2] << 8) | raw[i * 4 + 3];
		vdo_cnt = 4;
		break;
	default:
		memset(t->uvdm_digest, 0, sizeof(t->uvdm_digest));
		t->uvdm_state = CHOPIN_UVDM_NAN_ACK;
		return -EINVAL;
	}

	ret = chopin_tcpm_send_uvdm(hdr, vdos, vdo_cnt, resp, &resp_cnt, t->pd_session_seq);
	if (chopin_adapter_sync_locked(t))
		return -ESTALE;
	if (!ret && resp_cnt >= 1 && (resp[0] >> 16) == svid && (int)(resp[0] & 0xff) == cmd) {
		switch (cmd) {
		case CHOPIN_UVDM_CHARGER_VERSION:
			if (resp_cnt < 2)
				goto bad_resp;
			t->uvdm_ta_version = resp[1];
			break;
		case CHOPIN_UVDM_CHARGER_TEMP:
			if (resp_cnt < 2)
				goto bad_resp;
			t->uvdm_ta_temp = (resp[1] & 0xffff) * 10;
			break;
		case CHOPIN_UVDM_CHARGER_VOLTAGE:
			if (resp_cnt < 2)
				goto bad_resp;
			t->uvdm_ta_voltage = (resp[1] & 0xffff) * 10000;
			break;
		case CHOPIN_UVDM_AUTHENTICATION:
			if (resp_cnt < 5)
				goto bad_resp;
			for (i = 0; i < 4; i++)
				t->uvdm_digest[i] = resp[i + 1];
			break;
		default:
			break;
		}
		t->uvdm_state = cmd;
		return count;
	}
bad_resp:
	dev_warn_ratelimited(&t->client->dev, "adapter command %d failed: %d\n",
			     cmd, ret ?: -EPROTO);
	memset(t->uvdm_digest, 0, sizeof(t->uvdm_digest));
	t->uvdm_state = CHOPIN_UVDM_NAN_ACK;
	return count;
}
static DEVICE_ATTR_RW(request_vdm_cmd);

static ssize_t pdo_n_show(struct device *dev, struct device_attribute *attr, char *buf);
#define CHOPIN_PDO_ATTR(n) { .attr = { .name = __stringify(pdo##n), .mode = 0444 }, .show = pdo_n_show }
static struct device_attribute chopin_pdo_attrs[7] = {
	CHOPIN_PDO_ATTR(1), CHOPIN_PDO_ATTR(2), CHOPIN_PDO_ATTR(3), CHOPIN_PDO_ATTR(4),
	CHOPIN_PDO_ATTR(5), CHOPIN_PDO_ATTR(6), CHOPIN_PDO_ATTR(7),
};

static ssize_t pdo_n_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_tcpm_pd_info info;
	int idx = (int)(attr - chopin_pdo_attrs);
	u32 pdo = 0;

	if (idx < 0 || idx >= 7)
		return -EINVAL;
	if (!chopin_tcpm_get_info(&info) && info.attached && info.is_sink &&
	    idx < info.nr_source_caps)
		pdo = info.source_caps[idx];
	return sysfs_emit(buf, "%08x\n", pdo);
}

static struct attribute *chopin_adapter_attrs[] = {
	&dev_attr_name.attr,
	&dev_attr_adapter_svid.attr,
	&dev_attr_adapter_id.attr,
	&dev_attr_current_pr.attr,
	&dev_attr_current_state.attr,
	&dev_attr_verify_process.attr,
	&dev_attr_usbpd_verifed.attr,
	&dev_attr_request_vdm_cmd.attr,
	&chopin_pdo_attrs[0].attr,
	&chopin_pdo_attrs[1].attr,
	&chopin_pdo_attrs[2].attr,
	&chopin_pdo_attrs[3].attr,
	&chopin_pdo_attrs[4].attr,
	&chopin_pdo_attrs[5].attr,
	&chopin_pdo_attrs[6].attr,
	NULL,
};
ATTRIBUTE_GROUPS(chopin_adapter);

static void chopin_adapter_unregister(void *data)
{
	struct k10a_torch *t = data;

	if (t->adapter_dev) {
		device_unregister(t->adapter_dev);
		t->adapter_dev = NULL;
	}
	if (t->adapter_class) {
		class_destroy(t->adapter_class);
		t->adapter_class = NULL;
	}
}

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
	ret = chopin_cp_control(0, 0, false, false, 4800, NULL, NULL, NULL, NULL);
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
#define PPS_STEP_MA 50
#define PPS_MAX_MV 11000
#define PPS_MAX_MA 6200
#define UNVERIFIED_FCC_MA 4800
#define VERIFIED_FCC_MA 12400
#define SINGLE_PUMP_FCC_MA 6000
#define PPS_CV_MV 4450 /* K10A non-FFC target */
/* Positive policy result, distinct from hardware/TCPM negative errno. */
#define PPS_TICK_PAUSE 1

/* ti_ares/pd_policy_manager uses raw BMS deci-degrees, independently
 * of the switch charger's whole-degree JEITA current/voltage vote.
 */
static bool pps_eligible(struct k10a_torch *t, int mv, int soc, int temp, int level, int fcc)
{
	if (temp <= 50 || temp >= 480)
		t->pps_jeita_stop = true;
	else if (temp >= 70 && temp <= 460)
		t->pps_jeita_stop = false;
	if (t->pps_jeita_stop || level < 0 || level >= 14 || fcc < 2000 ||
	    mv < 3500 || mv >= PPS_CV_MV || soc < 0 || soc > 100)
		return false;
	return t->pps == PPS_RUN || (soc < 95 && mv <= PPS_CV_MV - 30);
}

static bool pps_dual_allowed(struct k10a_torch *t, int soc, int level)
{
	return soc < 80 && level < 9 && !t->low_ibus_single;
}

static bool pps_change_pumps(struct k10a_torch *t, int vbat, int ibus,
			     int min_ibus, int threshold)
{
	if (t->dual) {
		if (ibus > threshold)
			t->low_ibus_ticks = 0;
		else if (t->low_ibus_ticks < 40)
			t->low_ibus_ticks++;
		if (t->low_ibus_ticks >= 40 ||
		    (vbat > PPS_CV_MV - 60 && min_ibus < 450)) {
			t->low_ibus_single = true;
			t->low_ibus_ticks = 0;
			return true;
		}
	} else if (t->low_ibus_single && ibus > threshold + 200) {
		t->low_ibus_single = false;
		return true;
	}
	return false;
}

static bool pps_capable(const struct contract *pd)
{
	return pd->type == POWER_SUPPLY_USB_TYPE_PD_PPS ||
	       pd->type == POWER_SUPPLY_USB_TYPE_PD_PPS_SPR_AVS;
}

static int pps_current_limit(const struct contract *pd, int fcc_ma)
{
	int ma = pd->max_ma;

	/* ti_ares 33 W GaN margin and low-power PPS profile. */
	if (ma == 3000)
		ma -= 100;
	else if (ma <= 2000)
		ma = min(ma, 1500);
	return min3(ma, PPS_MAX_MA, fcc_ma / 2) / PPS_STEP_MA * PPS_STEP_MA;
}

static bool pps_paused(struct k10a_torch *t)
{
	/* Pair with result publication before using the verified session. */
	bool verified = smp_load_acquire(&t->pd_verified) &&
			READ_ONCE(t->verified_seq) == chopin_tcpm_session();

	return READ_ONCE(t->verify_process) || READ_ONCE(t->caps_refresh_pending) ||
	       t->pps_seq != chopin_tcpm_session() ||
	       (!verified && t->pps_ma > UNVERIFIED_FCC_MA / 2);
}

static int pps_next_mv(int mv, int vbat, int ibat, int ibus, int limit, int fcc_ma)
{
	int step_down = max(1000, fcc_ma - 150);
	int step_up = max(800, fcc_ma - 300);

	if (ibat > fcc_ma || ibus > limit || ibat < 0 || ibus < 0 ||
	    vbat >= PPS_CV_MV)
		return 0;
	if (vbat >= 4430 || ibat >= step_down || ibus >= limit - 50)
		return mv - PPS_STEP_MV;
	if (vbat < 4420 && ibat < step_up && ibus < limit - 150)
		return mv + PPS_STEP_MV;
	return mv;
}

/* One settling interval between contract changes and physical enable.
 * Only use the raised limit after both userspace verifications.
 */
static int pps_tick(struct k10a_torch *t, struct power_supply *psy,
		    struct contract *pd, int vbat, int ma, int fcc_ma, bool dual, int level)
{
	int ibat, ibus, min_ibus, target, ret;
	int desired_pps_ma;
	bool start, reduce;

	if (t->pps != PPS_IDLE && dual != t->dual)
		return PPS_TICK_PAUSE;

	desired_pps_ma = pps_current_limit(pd, fcc_ma);
	if (desired_pps_ma < 1000)
		return -EINVAL;
	if (t->pps == PPS_IDLE) {
		if (pd->online != 1 || chg_stop(t, false) ||
		    buck_set(t, 100, 0, 4450, 4400))
			return -EIO;
		t->pps = PPS_REQUEST;
		t->pps_ma = 0;
		t->pps_seq = chopin_tcpm_session();
		t->release_pps = true;
		ret = pd_write(t, psy, POWER_SUPPLY_PROP_ONLINE, 2);
		if (ret || t->closed || t->pps != PPS_REQUEST || pd_read(psy, pd))
			return -EIO;
	}
	if (pps_paused(t))
		return PPS_TICK_PAUSE;
	if (!pps_capable(pd) || pd->online != 2 || pd->max_mv < 9000 ||
	    pd->max_ma < 2000 || pd->min_mv < 0)
		return -EINVAL;
	if (t->pps == PPS_REQUEST) {
		t->pps_mv = (2 * vbat + 300) / PPS_STEP_MV * PPS_STEP_MV;
		if (t->pps_mv < pd->min_mv || t->pps_mv > pd->max_mv)
			return -ERANGE;
		t->dual = dual;
		t->low_ibus_ticks = 0;
		t->taper_ticks = 0;
		/* One pump carries the load during the first 30 ms. */
		t->pps_ma = pps_current_limit(pd, min(fcc_ma, SINGLE_PUMP_FCC_MA));
		if (pps_paused(t))
			return PPS_TICK_PAUSE;
		ret = pd_write(t, psy, POWER_SUPPLY_PROP_CURRENT_NOW, t->pps_ma * 1000);
		if (ret || t->pps != PPS_REQUEST)
			return -EIO;
		if (t->closed || pps_paused(t))
			return PPS_TICK_PAUSE;
		ret = pd_write(t, psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, t->pps_mv * 1000);
		if (ret || t->pps != PPS_REQUEST)
			return -EIO;
		if (t->closed || pps_paused(t))
			return PPS_TICK_PAUSE;
		t->pps = PPS_SETTLE;
		return 0;
	}
	if (chg_switch(t->client, CHG_CTRL2, CHG_EN, 0))
		return -EIO;
	if (pd->mv != t->pps_mv || pd->ma != t->pps_ma || pd->max_ma < t->pps_ma ||
	    pd->mv > min(pd->max_mv, PPS_MAX_MV) || pd->mv < pd->min_mv ||
	    ma > pd->ma * 2 || (t->pps == PPS_RUN && ma < 0))
		return -ERANGE;
	start = t->pps == PPS_SETTLE;
	if (start && t->pps_ma > desired_pps_ma)
		return PPS_TICK_PAUSE;
	if (t->closed || pps_paused(t) || !chopin_battery_authenticated() ||
	    chopin_battery_charge_limit() != level)
		return PPS_TICK_PAUSE;
	ret = chopin_cp_control(pd->mv, vbat, t->dual, start,
				min(pd->ma * 2, start ? fcc_ma : VERIFIED_FCC_MA),
				&ibus, &ibat, &min_ibus, &reduce);
	if (ret)
		return ret;
	if (start) {
		t->pps = PPS_RUN;
		return 0;
	}
	/* Adjust the current in place. Re-entering fixed PD on every
	 * 100/200 mA aging step prevents convergence near the CV knee.
	 */
	if (desired_pps_ma != t->pps_ma && (!reduce || desired_pps_ma < t->pps_ma)) {
		int next_ma = desired_pps_ma;

		if (pps_paused(t) || t->closed || !chopin_battery_authenticated() ||
		    chopin_battery_charge_limit() != level)
			return PPS_TICK_PAUSE;
		ret = pd_write(t, psy, POWER_SUPPLY_PROP_CURRENT_NOW, next_ma * 1000);
		if (ret || t->pps != PPS_RUN || pd_read(psy, pd) || pd->online != 2 ||
		    pd->ma != next_ma || pd->mv != t->pps_mv)
			return -EIO;
		t->pps_ma = next_ma;
		if (pps_paused(t) || t->closed)
			return PPS_TICK_PAUSE;
		if (max(ma, ibat) > min(fcc_ma, pd->ma * 2) || ibus > next_ma)
			reduce = true;
	}
	if (pps_change_pumps(t, vbat, ibus, min_ibus, chopin_pump_ibus_threshold()))
		return PPS_TICK_PAUSE;
	if (vbat > PPS_CV_MV - 80 && ma < 2100) {
		if (t->taper_ticks++ > 50) {
			t->taper_done = true;
			return PPS_TICK_PAUSE;
		}
	} else {
		t->taper_ticks = 0;
	}
	target = pps_next_mv(pd->mv, vbat, max(ma, ibat), ibus,
			     min(pd->ma, t->pps_ma), min(fcc_ma, pd->ma * 2));
	if (reduce)
		target = pd->mv - PPS_STEP_MV;
	if (!target || target < max(pd->min_mv, 2 * vbat) ||
	    target > min(pd->max_mv, PPS_MAX_MV) || target > 2 * vbat + 800)
		return -ERANGE;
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

/* K10A /charger and charger_ares/mtk_charger.c. The current votes
 * use mA; never round a fractional-mA ceiling up to a wire step.
 */
static int chopin_jeita(struct k10a_torch *t, int vbat, int temp, int *cv)
{
	int deg = temp / 10;

	if (temp < -100 || (t->jeita == JEITA_OFF_COLD && deg <= -9))
		t->jeita = JEITA_OFF_COLD;
	else if (temp >= 600 || (t->jeita == JEITA_OFF_HOT && deg >= 58))
		t->jeita = JEITA_OFF_HOT;
	else if (deg > 48 || (t->jeita == JEITA_WARM && deg >= 47))
		t->jeita = JEITA_WARM;
	else if (temp < 0 || (t->jeita == JEITA_SUBZERO && deg <= 1))
		t->jeita = JEITA_SUBZERO;
	else if (deg < 5 || (t->jeita == JEITA_0 && deg <= 6))
		t->jeita = JEITA_0;
	else if (deg < 10 || (t->jeita == JEITA_5 && deg <= 11))
		t->jeita = JEITA_5;
	else if (deg < 15 || (t->jeita == JEITA_10 && deg <= 17))
		t->jeita = JEITA_10;
	else
		t->jeita = JEITA_NORMAL;

	*cv = 4450;
	if (t->jeita != JEITA_SUBZERO)
		t->subzero_ma = 0;
	switch (t->jeita) {
	case JEITA_SUBZERO:
		if (vbat <= (t->subzero_ma ? 4140 : 4190)) {
			t->subzero_ma = 0;
			*cv = 4200;
			return 1000;
		}
		t->subzero_ma = max((t->subzero_ma ?: 1000) - 10, 744);
		return t->subzero_ma;
	case JEITA_0:
		return 2500;
	case JEITA_5:
		return 3475;
	case JEITA_10:
		return 5958;
	case JEITA_NORMAL:
		return 12400;
	case JEITA_WARM:
		*cv = 4100;
		return 2500;
	default:
		return 0;
	}
}

static int chopin_step_current(struct k10a_torch *t, int mv, int cycles, int budget)
{
	static const int steps[] = { 12400, 8937, 7447, 5958 };
	int limits[] = { cycles > 200 ? 4150 : 4200, 4300, 4400 };
	int step = 0, delta = cycles > 200 ? 200 : 100;
	int ma = min(budget, t->taper_ma ?: steps[0]);

	/* No fresh cycle count: keep the previous vote, or use the
	 * aged pack's voltage steps until its first successful read.
	 */
	if (cycles < 0) {
		if (t->taper_ma)
			return ma;
		limits[0] = 4150;
		while (step < ARRAY_SIZE(limits) && mv > limits[step] - 10)
			step++;
		return min(ma, steps[step]);
	}
	while (step < ARRAY_SIZE(limits) && mv > limits[step] - 10)
		step++;
	if (step && ma >= steps[step]) {
		t->taper_ma = max(ma - delta, steps[step]);
		t->taper_step = step;
	}
	if (t->taper_step && mv < limits[t->taper_step - 1] - 150)
		t->taper_ma = steps[--t->taper_step];
	return min(budget, t->taper_ma ?: steps[0]);
}

static int chopin_charge_budget(struct k10a_torch *t, int vbat, int temp, int clim,
				bool pd, bool qc, int *input, int *cv)
{
	static const int pd_ma[] = {
		12400, 11000, 10000, 8000, 7000, 6000, 5500, 5000,
		4200, 3000, 2500, 1500, 1000, 800, 500, 100
	};
	static const int qc2_ma[] = {
		1500, 1500, 1500, 1500, 1500, 1500, 1400, 1300,
		1200, 1100, 1000, 900, 800, 700, 600, 500
	};
	static const int dcp_ma[] = {
		1600, 1600, 1600, 1600, 1600, 1600, 1600, 1600,
		1600, 1600, 1600, 1600, 1500, 1400, 1200, 1000
	};
	struct power_supply *bms;
	union power_supply_propval cycles;
	int ma, count = -1;

	if (clim < 0 || clim >= ARRAY_SIZE(pd_ma))
		return 0;
	ma = chopin_jeita(t, vbat, temp, cv);
	if (!ma)
		return 0;
	if (pd)
		ma = min(ma, pd_ma[clim]);
	else
		*input = min(*input, qc ? qc2_ma[clim] : dcp_ma[clim]);

	bms = power_supply_get_by_name("bms");
	if (bms) {
		if (!power_supply_get_property(bms, POWER_SUPPLY_PROP_CYCLE_COUNT, &cycles))
			count = cycles.intval;
		power_supply_put(bms);
	}
	return chopin_step_current(t, vbat, count, ma);
}

static void chg_apply_policy(struct k10a_torch *t, struct power_supply *psy)
{
	struct contract pd = {};
	int fod, usb, port, vbat, batt_ma, soc, temp, qc = 0, status;
	int type = POWER_SUPPLY_USB_TYPE_UNKNOWN, mv = 5000, ma = 500;
	int input, charge, rc, cv = 4450;
	bool attached, valid, fixed, pps, allow_qc, policy_pause = false;

	t->poll_ms = 500;
	fod = i2c_smbus_read_byte_data(t->client, FOD_STAT);
	usb = i2c_smbus_read_byte_data(t->client, USB_STATUS);
	status = i2c_smbus_read_byte_data(t->client, CHG_STAT);
	attached = fod >= 0 && (fod & BIT(4)) && !t->sourcing && !t->stop_boost;
	port = usb < 0 ? 0 : (usb >> 4) & 7;
	if (!attached && fod >= 0) {
		t->blocked = false;
		t->taper_step = 0;
		t->taper_ma = 0;
		t->taper_done = false;
		t->low_ibus_single = false;
		t->low_ibus_ticks = 0;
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
	allow_qc = pd.online == 1 && pd.type == POWER_SUPPLY_USB_TYPE_C &&
		   port == 4 && time_after_eq(jiffies, t->qc_after) && temp >= 100 && temp <= 440;
	qc = chopin_hvdcp(allow_qc);
	if (qc < 0)
		goto stop;
	if (qc == 9000) {
		mv = qc;
		ma = 2000; /* QC2/3 compatibility mode, 18 W */
	}
	input = min(ma, 3000);
	if (fixed) {
		charge = 3000;
	} else if (qc == 9000) {
		input = min(input, 1500);
		charge = 2500;
	} else if (type == POWER_SUPPLY_USB_TYPE_DCP) {
		input = min(input, 1500);
		charge = 2000;
	} else {
		charge = input;
	}
	{
		int clim = chopin_battery_charge_limit();
		int budget = chopin_charge_budget(t, vbat, temp, clim, fixed || pps,
						  !!qc, &input, &cv);
		bool battery_ok = chopin_battery_authenticated();
		bool verified = smp_load_acquire(&t->pd_verified) &&
				READ_ONCE(t->verified_seq) == chopin_tcpm_session();
		bool dual = pps_dual_allowed(t, soc, clim);
		int pps_fcc = min(budget, verified ? VERIFIED_FCC_MA : UNVERIFIED_FCC_MA);

		if (!dual)
			pps_fcc = min(pps_fcc, SINGLE_PUMP_FCC_MA);
		if (vbat < PPS_CV_MV - 80)
			t->taper_done = false;
		policy_pause = !pps_eligible(t, vbat, soc, temp, clim, pps_fcc) ||
			       !battery_ok || t->taper_done ||
			       READ_ONCE(t->verify_process) ||
			       READ_ONCE(t->caps_refresh_pending) ||
			       (t->pps != PPS_IDLE && t->pps_seq != chopin_tcpm_session());
		if (budget < 100)
			goto stop;
		if (pps && !policy_pause && !t->blocked &&
		    (t->pps != PPS_IDLE || (fixed && !t->release_pps))) {
			/* The freezable worker must keep servicing the pump watchdog. */
			pm_wakeup_event(&t->client->dev, 2500);
			rc = pps_tick(t, psy, &pd, vbat, batt_ma, pps_fcc, dual, clim);
			if (rc) {
				if (rc == PPS_TICK_PAUSE)
					policy_pause = true;
				else
					t->blocked = true;
				goto stop;
			}
			t->poll_ms = t->pps != PPS_RUN ? 100 : vbat >= 4350 ? 200 : 500;
			chg_report(t, true, POWER_SUPPLY_USB_TYPE_PD_PPS,
				   pd.mv, pd.ma, false);
			return;
		}
		if (t->release_pps || pd.online == 2 || t->pps != PPS_IDLE)
			goto stop;
		charge = min(charge, budget);
		if (!battery_ok)
			charge = min(charge, 2000);
	}
	if (buck_set(t, input, charge, cv, max(4400, mv - 800)))
		goto stop;
	chg_report(t, true, type, mv, ma, qc == 9000);
	return;
stop:
	if (attached && t->pps != PPS_IDLE && !t->inhibit && !policy_pause)
		t->blocked = true;
	if (chg_stop(t, t->inhibit)) {
		t->blocked = true;
		dev_err_ratelimited(&t->client->dev, "charger shutdown unconfirmed\n");
	}
	chopin_hvdcp(false);
	/* Never move VBUS underneath a pump whose disable was not confirmed. */
	if (!t->closed && !t->stop_pending && (t->release_pps || pd.online == 2)) {
		t->release_pps = !!pd_write(t, psy, POWER_SUPPLY_PROP_ONLINE, 1);
		/* Re-read the fixed contract and battery before restoring the buck. */
		if (!t->closed && !t->release_pps)
			mod_delayed_work(system_freezable_wq, &t->chg_work, 0);
	}
	chg_report(t, attached, attached ? type : POWER_SUPPLY_USB_TYPE_UNKNOWN,
		   attached ? mv : 0, attached ? ma : 0, false);
}

/* uvdm_lock serializes authentication/result writers; lock order is
 * uvdm_lock -> t->lock. TCPM is only entered with t->lock dropped.
 * Exhaustion keeps the pump gate set, allowing conservative fixed charging.
 */
static void chopin_refresh_caps(struct k10a_torch *t, struct power_supply *psy)
{
	struct contract pd = {};
	u32 seq;
	int ret = -EAGAIN;

	lockdep_assert_held(&t->uvdm_lock);
	if (!t->caps_refresh_pending || !t->caps_attempts_left ||
	    !t->pd_verified || READ_ONCE(t->closed))
		return;
	if (time_after_eq(jiffies, t->caps_deadline)) {
		t->caps_attempts_left = 0;
		dev_warn(&t->client->dev, "source caps refresh expired; keeping fixed charging\n");
		return;
	}
	if (t->verify_process)
		return;
	seq = t->verified_seq;
	mutex_lock(&t->lock);
	if (t->closed || t->sourcing || t->stop_boost || !t->sink_enabled ||
	    !t->pd_ready || !t->irq_live)
		goto unlock;
	/* chg_stop() reads back both physical pump disable bits. */
	if (chg_stop(t, t->inhibit)) {
		t->blocked = true;
		goto unlock;
	}
	if (pd_read(psy, &pd))
		goto unlock;
	if (t->release_pps || pd.online == 2) {
		t->release_pps = true;
		ret = pd_write(t, psy, POWER_SUPPLY_PROP_ONLINE, 1);
		if (ret || t->closed || t->stop_pending || pd_read(psy, &pd))
			goto unlock;
	}
	if (pd.online != 1 || pd.mv != pd.max_mv ||
	    (pd.mv != 5000 && pd.mv != 9000) || pd.ma < 100 ||
	    (pd.type != POWER_SUPPLY_USB_TYPE_PD && !pps_capable(&pd)))
		goto unlock;
	t->release_pps = false;
	if (seq != chopin_tcpm_session())
		goto unlock;
	mutex_unlock(&t->lock);

	/* Returns success only after fresh Source_Cap, PS_RDY and SNK_READY.
	 * Pumps stay gated throughout the bounded wait and between attempts.
	 */
	t->caps_attempts_left--;
	ret = chopin_tcpm_request_source_caps(seq, t->adapter_svid == CHOPIN_MI_SVID);
	chopin_adapter_sync_locked(t);
	if (seq != t->pd_session_seq || READ_ONCE(t->closed))
		return;
	if (!ret) {
		t->caps_attempts_left = 0;
		WRITE_ONCE(t->caps_refresh_pending, false);
	} else if (ret != -EAGAIN && ret != -EBUSY && ret != -ETIMEDOUT) {
		t->caps_attempts_left = 0;
	}
	if (ret && !t->caps_attempts_left)
		dev_warn(&t->client->dev, "source caps refresh failed: %d; keeping fixed charging\n",
			 ret);
	return;
unlock:
	mutex_unlock(&t->lock);
}

static void chg_poll_work(struct work_struct *work)
{
	struct k10a_torch *t = container_of(to_delayed_work(work), struct k10a_torch, chg_work);
	struct power_supply *psy = power_supply_get_by_name(t->pd_name);

	mutex_lock(&t->uvdm_lock);
	chopin_adapter_sync_locked(t);
	chopin_refresh_caps(t, psy);
	mutex_unlock(&t->uvdm_lock);
	mutex_lock(&t->lock);
	if (!t->closed) {
		chg_apply_policy(t, psy);
		if (!t->closed)
			queue_delayed_work(system_freezable_wq, &t->chg_work,
					   t->usb_attached || t->stop_pending || t->release_pps ?
					   msecs_to_jiffies(t->poll_ms) : 3 * HZ);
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
		chopin_charge_bind(NULL, NULL, NULL);
	cancel_delayed_work_sync(&t->chg_work);
	if (t->release_pps && !t->stop_pending) {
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

static struct device *chopin_pmu_psy_parent(struct device *fallback, const char *path)
{
	struct device_node *np = of_find_node_by_path(path);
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
	mutex_init(&t->uvdm_lock);
	INIT_DELAYED_WORK(&t->chg_work, chg_poll_work);
	INIT_DELAYED_WORK(&t->otg_check, mt6360_otg_check);
	t->client = client;
	t->timeout_ms[0] = 400;
	t->timeout_ms[1] = 400;
	t->manage_charger = !!connector;
	i2c_set_clientdata(client, t);
	if (connector) {
		struct power_supply_config ac_cfg = { .drv_data = t, .attr_grp = source_groups };
		struct device *psy_parent = chopin_pmu_psy_parent(&client->dev, "/battery");
		struct device *usb_parent = chopin_pmu_psy_parent(&client->dev, "/mt_charger");
		struct device *pd_parent = chopin_pmu_psy_parent(&client->dev, "/pd_adapter");

		t->pd_name = devm_kasprintf(&client->dev, GFP_KERNEL,
					    "tcpm-source-psy-%s", dev_name(&client->dev));
		if (!t->pd_name)
			return -ENOMEM;
		t->usb_psy = power_supply_register(usb_parent, &usb_desc, &ac_cfg);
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

		t->adapter_class = class_create("Charging_Adapter");
		if (!IS_ERR(t->adapter_class)) {
			t->adapter_dev = device_create_with_groups(
				t->adapter_class, pd_parent, 0, t,
				chopin_adapter_groups, "pd_adapter");
			if (IS_ERR(t->adapter_dev)) {
				t->adapter_dev = NULL;
				class_destroy(t->adapter_class);
				t->adapter_class = NULL;
			} else if (devm_add_action_or_reset(&client->dev,
							    chopin_adapter_unregister, t)) {
				dev_warn(&client->dev, "failed to register Charging_Adapter cleanup\n");
			}
		} else {
			t->adapter_class = NULL;
		}
	}
	/* Install cleanup last so no IRQ, TCPM callback or poll can outlive
	 * its I2C client, power supply or extcon device.
	 */
	mutex_lock(&t->lock);
	ret = mt6360_boost_off(t);
	/* 14.5 V VIN OVP (3 << 5) matches stock 4.14 and covers 11 V 67W PPS & 12 V QC. */
	if (!ret && connector)
		ret = chg_switch(client, 0x61, GENMASK(6, 5), 3 << 5);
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
		ret = chopin_charge_bind(suspend_input, t, &t->chg_work);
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

/* Match the K10A MT6360 shutdown CC detach sequence. Merely leaving
 * Rd/Rd makes a laptop continue to see an attached sink while the SoC
 * changes from Android to the boot ROM and back. A reset of the TCPC
 * alone returns it to autonomous connection detection after detach.
 * Never run this sequence from probe rollback or runtime unbind.
 */
#define MT6360_TCPC_SWRESET     0xa0
#define MT6360_I2CRST_CTRL      0xbf
#define MT6360_CTD_CTRL2        0xec
#define MT6360_DIS_RPDET        BIT(7)
#define MT6360_RPDET_ONESHOT    BIT(6)

static int mt6360_shutdown_detach(struct regmap *map)
{
	const unsigned int rd = FIELD_PREP(TCPC_ROLE_CTRL_CC1, TCPC_ROLE_CTRL_CC_RD) |
				FIELD_PREP(TCPC_ROLE_CTRL_CC2, TCPC_ROLE_CTRL_CC_RD);
	const unsigned int open = FIELD_PREP(TCPC_ROLE_CTRL_CC1, TCPC_ROLE_CTRL_CC_OPEN) |
				  FIELD_PREP(TCPC_ROLE_CTRL_CC2, TCPC_ROLE_CTRL_CC_OPEN);
	int ret;

	ret = regmap_write(map, TCPC_ROLE_CTRL, TCPC_ROLE_CTRL_DRP | rd);
	if (!ret)
		ret = regmap_update_bits(map, MT6360_CTD_CTRL2,
					 MT6360_DIS_RPDET | MT6360_RPDET_ONESHOT,
					 MT6360_RPDET_ONESHOT);
	if (!ret)
		ret = regmap_write(map, TCPC_COMMAND, TCPC_CMD_LOOK4CONNECTION);
	if (!ret)
		ret = regmap_write(map, TCPC_ROLE_CTRL, open);
	if (!ret)
		ret = regmap_update_bits(map, MT6360_CTD_CTRL2,
					 MT6360_DIS_RPDET | MT6360_RPDET_ONESHOT,
					 MT6360_DIS_RPDET | MT6360_RPDET_ONESHOT);
	if (!ret)
		/* Last I2C transaction. The stock timeout is (4 + 1) * 12.5 ms. */
		ret = regmap_write(map, MT6360_I2CRST_CTRL, BIT(7) | 4);
	if (ret) {
		/* Do not leave CC open if the automatic reset failed to arm. */
		if (regmap_write(map, MT6360_TCPC_SWRESET, 1))
			regmap_write(map, TCPC_ROLE_CTRL, rd);
	} else {
		msleep(80);
	}
	return ret;
}

static void pmu_shutdown(struct i2c_client *client)
{
	struct k10a_torch *t = i2c_get_clientdata(client);
	int ret;

	if (!t)
		return;
	torch_quiesce(t);
	if (!t->manage_charger || !t->tcpc.regmap || t->sourcing || t->stop_boost ||
	    t->stop_pending || t->release_pps)
		return;
	ret = mt6360_shutdown_detach(t->tcpc.regmap);
	if (ret)
		dev_warn(&client->dev, "TCPC shutdown detach failed: %d\n", ret);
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
