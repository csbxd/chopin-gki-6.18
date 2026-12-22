// SPDX-License-Identifier: GPL-2.0-only
/*
 * ET7480 USB-C analog audio / USB D+/D- switch driver for chopin (I2C9 @ 0x42).
 * Exposes stock et7480_reg and et7480_switch_mode sysfs attributes.
 */
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/notifier.h>
#include <linux/pinctrl/consumer.h>
#include <linux/usb/typec_altmode.h>
#include <linux/usb/typec_mux.h>
#include <linux/workqueue.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>

#define ET7480_REG_ID		0x00
#define ET7480_REG_OVP_STAT	0x01
#define ET7480_REG_SW_EN	0x04
#define ET7480_REG_SW_SEL	0x05
#define ET7480_REG_SW_STAT0	0x06
#define ET7480_REG_SW_STAT1	0x07
#define ET7480_FUNCTION		0x12
#define ET7480_JACK		0x17
#define ET7480_DETECT		0x18
#define DIO4480_ID		0xf1
#define ET7480_REG_RESET	0x1e

struct chopin_et7480 {
	struct i2c_client *client;
	struct mutex lock;
	struct pinctrl *pins;
	struct pinctrl_state *uart_on, *uart_off;
	struct typec_mux_dev *mux;
	struct delayed_work detect;
	bool automatic, plugged;
	u8 chip_id;
	u8 mode; /* 0 = USB, 1 = Analog Headset, 2 = Headset reversed */
};

/* ACCDET consumes debounced attach/detach events in process context.
 * Callback data is the I2C device, matched by et7480-i2c-handle.
 */
static BLOCKING_NOTIFIER_HEAD(et7480_chain);
static DEFINE_MUTEX(et7480_bind_lock);
static struct chopin_et7480 *et7480_bound;

int chopin_et7480_direction(void);

int chopin_et7480_direction(void)
{
	struct chopin_et7480 *et;
	int ret;

	guard(mutex)(&et7480_bind_lock);
	et = et7480_bound;
	if (!et)
		return -ENODEV;
	guard(mutex)(&et->lock);
	ret = i2c_smbus_read_byte_data(et->client, ET7480_JACK);
	return ret < 0 ? ret : ret == 0x04;
}
EXPORT_SYMBOL_GPL(chopin_et7480_direction);

int chopin_et7480_register(struct notifier_block *nb);
int chopin_et7480_unregister(struct notifier_block *nb);

int chopin_et7480_register(struct notifier_block *nb)
{
	struct chopin_et7480 *et;
	int ret;

	guard(mutex)(&et7480_bind_lock);
	et = et7480_bound;
	if (!et)
		return -EPROBE_DEFER;
	guard(mutex)(&et->lock);
	ret = blocking_notifier_chain_register(&et7480_chain, nb);
	if (!ret && et->plugged) {
		ret = notifier_to_errno(nb->notifier_call(nb, true, &et->client->dev));
		if (ret)
			blocking_notifier_chain_unregister(&et7480_chain, nb);
	}
	return ret;
}
EXPORT_SYMBOL_GPL(chopin_et7480_register);

int chopin_et7480_unregister(struct notifier_block *nb)
{
	return blocking_notifier_chain_unregister(&et7480_chain, nb);
}
EXPORT_SYMBOL_GPL(chopin_et7480_unregister);

static void et7480_report(struct chopin_et7480 *et, bool plugged)
{
	if (et->plugged == plugged)
		return;
	et->plugged = plugged;
	blocking_notifier_call_chain(&et7480_chain, plugged, &et->client->dev);
}

static int et7480_route(struct i2c_client *c, u8 sel, u8 enable)
{
	int ret;

	ret = i2c_smbus_write_byte_data(c, ET7480_REG_SW_EN, 0x80);
	if (!ret)
		ret = i2c_smbus_write_byte_data(c, ET7480_REG_SW_SEL, sel);
	if (ret)
		return ret;
	usleep_range(50, 60);
	return i2c_smbus_write_byte_data(c, ET7480_REG_SW_EN, enable);
}

static int et7480_reset(struct i2c_client *c)
{
	int ret = i2c_smbus_write_byte_data(c, ET7480_REG_RESET, 1);

	if (!ret)
		usleep_range(1000, 1500);
	return ret;
}

static int et7480_usb(struct chopin_et7480 *et)
{
	struct i2c_client *c = et->client;
	int ret;

	et->automatic = false;
	cancel_delayed_work(&et->detect);
	et7480_report(et, false);
	if (et->chip_id == DIO4480_ID)
		ret = et7480_reset(c);
	else
		ret = i2c_smbus_write_byte_data(c, ET7480_FUNCTION, 0x48);
	if (!ret)
		ret = et7480_route(c, 0x18, 0x98);
	if (!ret && et->pins)
		ret = pinctrl_select_state(et->pins, et->uart_on);
	et->mode = ret ? U8_MAX : 0;
	return ret;
}

static void et7480_detect(struct work_struct *work)
{
	struct chopin_et7480 *et = container_of(to_delayed_work(work),
						struct chopin_et7480, detect);
	struct i2c_client *c = et->client;
	int irq, jack, sel, en, ret = 0;

	guard(mutex)(&et->lock);
	if (!et->automatic)
		return;
	irq = i2c_smbus_read_byte_data(c, ET7480_DETECT);
	jack = i2c_smbus_read_byte_data(c, ET7480_JACK);
	if (irq < 0 || jack < 0)
		goto fail;
	if (et->chip_id == DIO4480_ID) {
		if (jack == 1) {
			ret = et7480_reset(c);
			if (!ret)
				ret = et7480_route(c, 0, 0x9f);
		}
		if (!ret) {
			msleep(20);
			et7480_report(et, true);
		}
	} else if ((irq & BIT(2)) && (jack & BIT(1))) {
		/* Three-pole accessory. Connect the sense line to SBU2. */
		sel = i2c_smbus_read_byte_data(c, ET7480_REG_SW_SEL);
		en = i2c_smbus_read_byte_data(c, ET7480_REG_SW_EN);
		if (sel < 0 || en < 0)
			goto fail;
		ret = et7480_route(c, sel & ~BIT(1), en | BIT(1));
	}
	if (!ret)
		return;
fail:
	dev_err(&c->dev, "jack detection failed, restoring USB\n");
	et7480_usb(et);
}

static int et7480_apply_mode(struct chopin_et7480 *et, u8 mode, bool automatic)
{
	struct i2c_client *c = et->client;
	bool dio = et->chip_id == DIO4480_ID;
	int ret;

	if (!mode)
		return et7480_usb(et);
	if (et->pins) {
		ret = pinctrl_select_state(et->pins, et->uart_off);
		if (ret)
			return ret;
	}
	et->automatic = automatic;
	if (automatic && dio)
		ret = et7480_reset(c);
	else
		ret = et7480_route(c, mode == 1 ? 0x07 : 0, 0x9f);
	if (!ret)
		ret = i2c_smbus_write_byte_data(c, ET7480_FUNCTION, automatic ? 0x49 : 0x48);
	if (ret) {
		et7480_usb(et);
		return ret;
	}
	et->mode = mode;
	if (!automatic || !dio)
		et7480_report(et, true);
	if (automatic)
		mod_delayed_work(system_freezable_wq, &et->detect,
				 msecs_to_jiffies(dio ? 1000 : 200));
	return 0;
}

static int et7480_mux_set(struct typec_mux_dev *mux, struct typec_mux_state *state)
{
	struct chopin_et7480 *et = typec_mux_get_drvdata(mux);
	bool audio = state->mode == TYPEC_MODE_AUDIO;

	guard(mutex)(&et->lock);
	if ((audio && et->automatic) || (!audio && !et->mode))
		return 0;
	return et7480_apply_mode(et, audio ? 2 : 0, audio);
}

static ssize_t et7480_reg_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_et7480 *et = dev_get_drvdata(dev);
	static const u8 regs[] = { 0x00, 0x01, 0x04, 0x05, 0x06, 0x07 };
	int i, v, len = 0;

	guard(mutex)(&et->lock);
	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		v = i2c_smbus_read_byte_data(et->client, regs[i]);
		if (v < 0)
			return v;
		len += sysfs_emit_at(buf, len, "0x%02x=0x%02x\n", regs[i], v);
	}
	return len;
}
static DEVICE_ATTR_RO(et7480_reg);

static ssize_t et7480_switch_mode_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_et7480 *et = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", READ_ONCE(et->mode));
}

static ssize_t et7480_switch_mode_store(struct device *dev, struct device_attribute *attr,
					const char *buf, size_t count)
{
	struct chopin_et7480 *et = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	if (kstrtouint(buf, 0, &val) || val > 2)
		return -EINVAL;
	guard(mutex)(&et->lock);
	ret = et7480_apply_mode(et, val, false);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(et7480_switch_mode);

static struct attribute *et7480_attrs[] = {
	&dev_attr_et7480_reg.attr,
	&dev_attr_et7480_switch_mode.attr,
	NULL,
};
ATTRIBUTE_GROUPS(et7480);

static int chopin_et7480_probe(struct i2c_client *client)
{
	struct chopin_et7480 *et;
	struct typec_mux_desc desc = {
		.fwnode = dev_fwnode(&client->dev),
		.set = et7480_mux_set,
	};
	int id, ret, reg;

	if (client->addr != 0x42)
		return -ENODEV;
	id = i2c_smbus_read_byte_data(client, ET7480_REG_ID);
	if (id < 0)
		return id;

	et = devm_kzalloc(&client->dev, sizeof(*et), GFP_KERNEL);
	if (!et)
		return -ENOMEM;
	mutex_init(&et->lock);
	et->client = client;
	et->chip_id = id;
	i2c_set_clientdata(client, et);

	INIT_DELAYED_WORK(&et->detect, et7480_detect);
	if (device_property_present(&client->dev, "pinctrl-names")) {
		et->pins = devm_pinctrl_get(&client->dev);
		if (IS_ERR(et->pins))
			return PTR_ERR(et->pins);
		et->uart_on = pinctrl_lookup_state(et->pins, "uart_enable");
		et->uart_off = pinctrl_lookup_state(et->pins, "uart_disable");
		if (IS_ERR(et->uart_on) || IS_ERR(et->uart_off))
			return -EINVAL;
	}
	if (id == 0x88) {
		for (reg = 0x08; reg <= 0x10; reg++) {
			ret = i2c_smbus_write_byte_data(client, reg, 0);
			if (ret)
				return ret;
		}
		ret = i2c_smbus_write_byte_data(client, 0x1f, 7);
		if (ret)
			return ret;
	}
	ret = et7480_usb(et);
	if (ret)
		return dev_err_probe(&client->dev, ret, "USB route\n");
	desc.drvdata = et;
	et->mux = typec_mux_register(&client->dev, &desc);
	if (IS_ERR(et->mux))
		return PTR_ERR(et->mux);
	scoped_guard(mutex, &et7480_bind_lock)
		et7480_bound = et;
	dev_info(&client->dev, "chopin-et7480 ready chip_id=0x%02x\n", et->chip_id);
	return 0;
}

static void chopin_et7480_remove(struct i2c_client *client)
{
	struct chopin_et7480 *et = i2c_get_clientdata(client);

	scoped_guard(mutex, &et7480_bind_lock)
		et7480_bound = NULL;
	typec_mux_unregister(et->mux);
	cancel_delayed_work_sync(&et->detect);
	guard(mutex)(&et->lock);
	et7480_usb(et);
}

static const struct of_device_id et7480_of[] = {
	{ .compatible = "mediatek,et7480-audioswitch" },
	{ .compatible = "mediatek,et7480-driver" },
	{ .compatible = "xiaomi,chopin-et7480" },
	{}
};
MODULE_DEVICE_TABLE(of, et7480_of);

static struct i2c_driver chopin_et7480_driver = {
	.driver = {
		.name = "chopin-et7480",
		.of_match_table = et7480_of,
		.dev_groups = et7480_groups,
	},
	.probe = chopin_et7480_probe,
	.remove = chopin_et7480_remove,
};
module_i2c_driver(chopin_et7480_driver);
MODULE_DESCRIPTION("Chopin ET7480 USB-C audio switch driver");
MODULE_LICENSE("GPL");
