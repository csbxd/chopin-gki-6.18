// SPDX-License-Identifier: GPL-2.0-only
/*
 * Supervised chopin USB sink profile. Read the PMIC CHRDET signal through
 * the existing MT6359 regmap. Do not change the power path, charging policy,
 * current limit, voltage, charger classification or Type-C role.
 */
#include <linux/device.h>
#include <linux/module.h>
#include <linux/mfd/mt6359/registers.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

/* MT6359 and MT6359P vendor PMIC_RGS_CHRDET: CHR_CON0 bit 0. */
#define CHOPIN_CHR_CON0 0x0a88
#define CHOPIN_CHRDET BIT(0)

struct chopin_usb_supply {
	struct regmap *pmic;
	struct power_supply *psy;
	struct delayed_work poll;
	int online;
};

static int chopin_usb_detect(struct regmap *map)
{
	unsigned int value;
	int ret;

	ret = regmap_read(map, CHOPIN_CHR_CON0, &value);
	if (ret)
		return ret;
	if (value == 0xffff)
		return -EIO;
	return !!(value & CHOPIN_CHRDET);
}

static enum power_supply_property chopin_usb_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
};

static int chopin_usb_get(struct power_supply *psy, enum power_supply_property p,
			  union power_supply_propval *v)
{
	struct chopin_usb_supply *usb = power_supply_get_drvdata(psy);
	int online = READ_ONCE(usb->online);

	if (p != POWER_SUPPLY_PROP_PRESENT && p != POWER_SUPPLY_PROP_ONLINE)
		return -EINVAL;
	if (online < 0)
		return -ENODATA;

	v->intval = online;
	return 0;
}

static const struct power_supply_desc chopin_usb_desc = {
	.name = "usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = chopin_usb_props,
	.num_properties = ARRAY_SIZE(chopin_usb_props),
	.get_property = chopin_usb_get,
};

static void chopin_usb_poll(struct work_struct *work)
{
	struct chopin_usb_supply *usb = container_of(to_delayed_work(work),
						    struct chopin_usb_supply, poll);
	int online = chopin_usb_detect(usb->pmic);

	if (online != READ_ONCE(usb->online)) {
		WRITE_ONCE(usb->online, online);
		power_supply_changed(usb->psy);
	}
	queue_delayed_work(system_freezable_wq, &usb->poll, 2 * HZ);
}

static void chopin_usb_cancel(void *data)
{
	struct chopin_usb_supply *usb = data;

	cancel_delayed_work_sync(&usb->poll);
}

static int chopin_usb_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct power_supply_config config = {};
	struct platform_device *pmic;
	struct mt6397_chip *chip;
	struct device_node *np;
	struct chopin_usb_supply *usb;
	unsigned int id;
	int ret;

	usb = devm_kzalloc(dev, sizeof(*usb), GFP_KERNEL);
	if (!usb)
		return -ENOMEM;
	np = of_parse_phandle(dev->of_node, "xiaomi,detect-pmic", 0);
	if (!np)
		return -ENODEV;
	if (!of_device_is_compatible(np, "mediatek,mt6359")) {
		of_node_put(np);
		return -ENODEV;
	}
	pmic = of_find_device_by_node(np);
	of_node_put(np);
	if (!pmic)
		return -EPROBE_DEFER;
	/* Keep the supplier bound while checking the MFD and acquiring its
	 * regmap. The managed link orders later suspend and removal.
	 */
	device_lock(&pmic->dev);
	ret = -EPROBE_DEFER;
	if (device_is_bound(&pmic->dev)) {
		chip = dev_get_drvdata(&pmic->dev);
		if (!chip || chip->chip_id != MT6359_CHIP_ID || !chip->regmap)
			ret = -ENODEV;
		else if (!device_link_add(dev, &pmic->dev, DL_FLAG_AUTOREMOVE_CONSUMER))
			ret = -EINVAL;
		else {
			usb->pmic = chip->regmap;
			ret = 0;
		}
	}
	device_unlock(&pmic->dev);
	put_device(&pmic->dev);
	if (ret)
		return dev_err_probe(dev, ret, "MT6359 supplier unavailable\n");

	ret = regmap_read(usb->pmic, MT6359_SWCID, &id);
	if (ret)
		return ret;
	if ((id >> 8) != MT6359_CHIP_ID)
		return -ENODEV;
	usb->online = chopin_usb_detect(usb->pmic);
	if (usb->online < 0)
		return dev_err_probe(dev, usb->online, "CHRDET unavailable\n");

	config.drv_data = usb;
	usb->psy = devm_power_supply_register(dev, &chopin_usb_desc, &config);
	if (IS_ERR(usb->psy))
		return dev_err_probe(dev, PTR_ERR(usb->psy), "USB supply registration\n");
	INIT_DELAYED_WORK(&usb->poll, chopin_usb_poll);
	ret = devm_add_action_or_reset(dev, chopin_usb_cancel, usb);
	if (ret)
		return ret;
	queue_delayed_work(system_freezable_wq, &usb->poll, 2 * HZ);
	dev_info(dev, "chopin MT6359 CHRDET=%d (read-only)\n", usb->online);
	return 0;
}

static const struct of_device_id chopin_usb_match[] = {
	{ .compatible = "xiaomi,chopin-usb-detect" },
	{}
};

static struct platform_driver chopin_usb_driver = {
	.probe = chopin_usb_probe,
	.driver = {
		.name = "chopin-usb-detect",
		.of_match_table = chopin_usb_match,
	},
};
builtin_platform_driver(chopin_usb_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin MT6359 USB power detection");
