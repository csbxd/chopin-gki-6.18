// SPDX-License-Identifier: GPL-2.0-only
// Read-only MT6360 PMU observer for K10A. No TCPC, regulator or charger writes.
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>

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
	if (client->addr != 0x34 ||
	    !i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_READ_BYTE_DATA))
		return -ENODEV;
	return 0;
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
};
module_i2c_driver(pmu_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("K10A MT6360 PMU status observer");
