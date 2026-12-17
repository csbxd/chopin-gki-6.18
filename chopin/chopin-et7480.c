// SPDX-License-Identifier: GPL-2.0-only
/*
 * ET7480 USB-C analog audio / USB D+/D- switch driver for chopin (I2C9 @ 0x42).
 * Exposes stock et7480_reg and et7480_switch_mode sysfs attributes.
 */
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>

#define ET7480_REG_ID		0x00
#define ET7480_REG_OVP_STAT	0x01
#define ET7480_REG_SW_EN	0x04
#define ET7480_REG_SW_SEL	0x05
#define ET7480_REG_SW_STAT0	0x06
#define ET7480_REG_SW_STAT1	0x07
#define ET7480_REG_RESET	0x1e

struct chopin_et7480 {
	struct i2c_client *client;
	struct mutex lock;
	u8 chip_id;
	u8 mode; /* 0 = USB, 1 = Analog Headset, 2 = Headset reversed */
};

static int et7480_apply_mode(struct chopin_et7480 *et, u8 mode)
{
	struct i2c_client *c = et->client;
	int ret;

	switch (mode) {
	case 0: /* USB D+/D- normal */
		ret = i2c_smbus_write_byte_data(c, ET7480_REG_SW_SEL, 0x18);
		if (!ret)
			ret = i2c_smbus_write_byte_data(c, ET7480_REG_SW_EN, 0x98);
		break;
	case 1: /* 3.5mm analog audio (SBU1=MIC, SBU2=AGND) */
		ret = i2c_smbus_write_byte_data(c, ET7480_REG_SW_SEL, 0x07);
		if (!ret)
			ret = i2c_smbus_write_byte_data(c, ET7480_REG_SW_EN, 0x9f);
		break;
	case 2: /* 3.5mm analog audio reversed (SBU2=MIC, SBU1=AGND) */
		ret = i2c_smbus_write_byte_data(c, ET7480_REG_SW_SEL, 0x00);
		if (!ret)
			ret = i2c_smbus_write_byte_data(c, ET7480_REG_SW_EN, 0x9f);
		break;
	default:
		return -EINVAL;
	}
	if (!ret)
		et->mode = mode;
	return ret;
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
	ret = et7480_apply_mode(et, val);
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
	int id;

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

	/* Ensure default USB D+/D- path stays cleanly connected. */
	et7480_apply_mode(et, 0);
	dev_info(&client->dev, "chopin-et7480 ready chip_id=0x%02x\n", et->chip_id);
	return 0;
}

static const struct of_device_id et7480_of[] = {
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
};
module_i2c_driver(chopin_et7480_driver);
MODULE_DESCRIPTION("Chopin ET7480 USB-C audio switch driver");
MODULE_LICENSE("GPL");
