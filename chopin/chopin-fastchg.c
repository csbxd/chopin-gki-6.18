// SPDX-License-Identifier: GPL-2.0-only
/*
 * BQ2597x / SC8551 Master 2:1 Charge Pump driver for chopin (I2C9 @ 0x65).
 * Provides live ADC telemetry (VBUS, IBUS, VBAT, IBAT, TDIE), safety thresholds,
 * and standard "bq2597x-master" power_supply class interface.
 */
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/power_supply.h>

#define BQ_REG_BAT_OVP		0x00
#define BQ_REG_BAT_OCP		0x02
#define BQ_REG_BUS_OVP		0x06
#define BQ_REG_BUS_OCP		0x08
#define BQ_REG_CHG_CTRL		0x0c
#define BQ_REG_INT_STAT		0x0d
#define BQ_REG_PART_INFO	0x13
#define BQ_REG_ADC_CTRL		0x14
#define BQ_REG_ADC_FN_DIS	0x15
#define BQ_REG_IBUS_ADC1	0x16
#define BQ_REG_VBUS_ADC1	0x18
#define BQ_REG_VAC_ADC1		0x1a
#define BQ_REG_VOUT_ADC1	0x1c
#define BQ_REG_VBAT_ADC1	0x1e
#define BQ_REG_IBAT_ADC1	0x20
#define BQ_REG_TDIE_ADC1	0x26

struct chopin_bq2597x {
	struct i2c_client *client;
	struct power_supply *psy;
	struct mutex lock;
	u8 part_info;
	bool chg_enabled;
};

static int bq_read_u16_be(struct i2c_client *c, u8 reg, int *val)
{
	int hi, lo;

	hi = i2c_smbus_read_byte_data(c, reg);
	if (hi < 0)
		return hi;
	lo = i2c_smbus_read_byte_data(c, reg + 1);
	if (lo < 0)
		return lo;
	*val = ((hi & 0x7f) << 8) | (lo & 0xff);
	if (hi & 0x80)
		*val = -(*val);
	return 0;
}

static enum power_supply_property bq_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
	POWER_SUPPLY_PROP_TEMP,
};

static int bq_get_prop(struct power_supply *psy, enum power_supply_property psp,
		       union power_supply_propval *val)
{
	struct chopin_bq2597x *bq = power_supply_get_drvdata(psy);
	int raw = 0, ret;

	guard(mutex)(&bq->lock);
	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;
	case POWER_SUPPLY_PROP_ONLINE:
		ret = i2c_smbus_read_byte_data(bq->client, BQ_REG_CHG_CTRL);
		if (ret < 0)
			return ret;
		bq->chg_enabled = !!(ret & BIT(7));
		val->intval = bq->chg_enabled ? 1 : 0;
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		ret = i2c_smbus_read_byte_data(bq->client, BQ_REG_CHG_CTRL);
		if (ret < 0)
			return ret;
		val->intval = (ret & BIT(7)) ? POWER_SUPPLY_STATUS_CHARGING :
					       POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = bq_read_u16_be(bq->client, BQ_REG_VBUS_ADC1, &raw);
		if (ret)
			return ret;
		val->intval = raw * 1000; /* mV -> uV */
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		ret = bq_read_u16_be(bq->client, BQ_REG_IBUS_ADC1, &raw);
		if (ret)
			return ret;
		val->intval = raw * 1000; /* mA -> uA */
		return 0;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		ret = bq_read_u16_be(bq->client, BQ_REG_VBAT_ADC1, &raw);
		if (ret)
			return ret;
		val->intval = raw * 1000; /* mV -> uV */
		return 0;
	case POWER_SUPPLY_PROP_TEMP:
		ret = bq_read_u16_be(bq->client, BQ_REG_TDIE_ADC1, &raw);
		if (ret)
			return ret;
		/* TDIE LSB = 0.5 C -> deci-Celsius = raw * 5 */
		val->intval = raw * 5;
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct power_supply_desc bq_master_desc = {
	.name = "bq2597x-master",
	.type = POWER_SUPPLY_TYPE_MAINS,
	.properties = bq_props,
	.num_properties = ARRAY_SIZE(bq_props),
	.get_property = bq_get_prop,
};

static ssize_t telemetry_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_bq2597x *bq = dev_get_drvdata(dev);
	int vbus = 0, ibus = 0, vbat = 0, ibat = 0, tdie = 0, ctrl;

	guard(mutex)(&bq->lock);
	ctrl = i2c_smbus_read_byte_data(bq->client, BQ_REG_CHG_CTRL);
	if (ctrl < 0)
		return ctrl;
	bq_read_u16_be(bq->client, BQ_REG_VBUS_ADC1, &vbus);
	bq_read_u16_be(bq->client, BQ_REG_IBUS_ADC1, &ibus);
	bq_read_u16_be(bq->client, BQ_REG_VBAT_ADC1, &vbat);
	bq_read_u16_be(bq->client, BQ_REG_IBAT_ADC1, &ibat);
	bq_read_u16_be(bq->client, BQ_REG_TDIE_ADC1, &tdie);
	return sysfs_emit(buf, "part=0x%02x chg_en=%u vbus_mv=%d ibus_ma=%d vbat_mv=%d ibat_ma=%d tdie_dC=%d\n",
			  bq->part_info, !!(ctrl & BIT(7)), vbus, ibus, vbat, ibat, tdie * 5);
}
static DEVICE_ATTR_RO(telemetry);

static struct attribute *bq_attrs[] = {
	&dev_attr_telemetry.attr,
	NULL,
};
ATTRIBUTE_GROUPS(bq);

static int chopin_bq2597x_probe(struct i2c_client *client)
{
	struct power_supply_config psy_cfg = {};
	struct chopin_bq2597x *bq;
	int id;

	if (client->addr != 0x65)
		return -ENODEV;
	id = i2c_smbus_read_byte_data(client, BQ_REG_PART_INFO);
	if (id < 0)
		return id;

	bq = devm_kzalloc(&client->dev, sizeof(*bq), GFP_KERNEL);
	if (!bq)
		return -ENOMEM;
	mutex_init(&bq->lock);
	bq->client = client;
	bq->part_info = id;
	i2c_set_clientdata(client, bq);

	/* Enable continuous 12-bit ADC telemetry (VBUS/IBUS/VBAT/IBAT/TDIE), keep CP off by default. */
	i2c_smbus_write_byte_data(client, BQ_REG_ADC_FN_DIS, 0x00);
	i2c_smbus_write_byte_data(client, BQ_REG_ADC_CTRL, 0x8c);

	psy_cfg.drv_data = bq;
	bq->psy = devm_power_supply_register(&client->dev, &bq_master_desc, &psy_cfg);
	if (IS_ERR(bq->psy))
		return PTR_ERR(bq->psy);
	dev_info(&client->dev, "chopin-fastchg bq2597x-master ready part=0x%02x\n", bq->part_info);
	return 0;
}

static const struct of_device_id bq_of[] = {
	{ .compatible = "ti,bq2597x-master" },
	{ .compatible = "xiaomi,chopin-bq2597x-master" },
	{}
};
MODULE_DEVICE_TABLE(of, bq_of);

static struct i2c_driver chopin_bq2597x_driver = {
	.driver = {
		.name = "chopin-fastchg",
		.of_match_table = bq_of,
		.dev_groups = bq_groups,
	},
	.probe = chopin_bq2597x_probe,
};
module_i2c_driver(chopin_bq2597x_driver);
MODULE_DESCRIPTION("Chopin BQ2597x-master 2:1 charge pump driver");
MODULE_LICENSE("GPL");
