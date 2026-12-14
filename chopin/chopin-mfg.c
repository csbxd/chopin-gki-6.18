// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal boot-rate MT6893 MFG clock for the K10A. The firmware owns the
 * PLL and voltage selections. No DVFS, overclock or user-writable registers.
 * Power sequence follows the MT6891-Mainline clk-mt6893-pg and Panfrost
 * integration at db705ec9e0791ddf3792f6dcd66daa8e9ae55f40.
 */
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>

#define MFG0_PWR_CON	0x308
#define PWR_RST_B	BIT(0)
#define PWR_ISO		BIT(1)
#define PWR_ON		(BIT(2) | BIT(3))
#define PWR_CLK_DIS	BIT(4)
#define PWR_SRAM_PDN	BIT(8)

static int chopin_mfg_setup(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *node;
	struct resource spm, *res;
	struct regulator *sram, *gpu;
	struct clk_hw *gate;
	void __iomem *base, *power;
	u32 val, expected;
	int ret, i;

	if (!of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-vm-session"))
		return -ENODEV;
	base = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	if (IS_ERR(base))
		return PTR_ERR(base);
	if (res->start != 0x13fbf000 || resource_size(res) != 0x1000)
		return -EINVAL;
	node = of_parse_phandle(dev->of_node, "xiaomi,scpsys", 0);
	if (!node)
		return -EINVAL;
	ret = of_address_to_resource(node, 1, &spm);
	of_node_put(node);
	if (ret || spm.start != 0x10006000 || resource_size(&spm) != 0x1000)
		return -EINVAL;
	power = devm_ioremap(dev, spm.start, resource_size(&spm));
	if (!power)
		return -ENOMEM;
	sram = devm_regulator_get(dev, "sram");
	if (IS_ERR(sram))
		return dev_err_probe(dev, PTR_ERR(sram), "SRAM rail\n");
	gpu = devm_regulator_get(dev, "core");
	if (IS_ERR(gpu))
		return dev_err_probe(dev, PTR_ERR(gpu), "MFG rail\n");

	ret = regulator_enable(sram);
	if (ret)
		return ret;
	ret = regulator_enable(gpu);
	if (ret) {
		regulator_disable(sram);
		return ret;
	}
	/* The board does not support dynamic power collapse here. Keep both
	 * supplies voted on once we have touched the seven power islands. */
	dev_set_drvdata(dev, gpu);
	expected = PWR_RST_B | PWR_ON;
	for (i = 0; i < 7; i++) {
		void __iomem *reg = power + MFG0_PWR_CON + 4 * i;

		writel(0x0b160001, power);
		writel(readl(reg) | PWR_ON, reg);
		msleep(30);
		val = readl(reg) & ~(PWR_CLK_DIS | PWR_ISO | PWR_SRAM_PDN);
		writel(val, reg);
		writel(val | PWR_RST_B, reg);
		msleep(30);
		if ((readl(reg) & (expected | PWR_CLK_DIS | PWR_ISO | PWR_SRAM_PDN)) != expected)
			return dev_err_probe(dev, -EIO, "MFG%d control readback\n", i);
	}

	/* BG3D is an active-low gate in the MFGCFG block. */
	writel(BIT(0), base + 0x08);
	ret = readl_poll_timeout(base, val, !(val & BIT(0)), 10, 10000);
	if (ret)
		return dev_err_probe(dev, ret, "BG3D clock not enabled\n");
	writel(readl(base + 0x20) | GENMASK(25, 22), base + 0x20);
	writel(readl(base + 0x2c) | GENMASK(15, 12), base + 0x2c);
	writel(readl(base + 0xb0) & ~(GENMASK(10, 8) | BIT(19)), base + 0xb0);
	writel(readl(base + 0xb4) | BIT(4), base + 0xb4);
	writel(readl(base + 0x24) | BIT(0), base + 0x24);
	readl(base + 0x24);

	/* Nominal handoff rate for the fixed-frequency consumer. */
	gate = devm_clk_hw_register_fixed_rate(dev, "chopin-mfg-boot", NULL, 0, 350000000);
	if (IS_ERR(gate))
		return PTR_ERR(gate);
	dev_info(dev, "MFG handoff complete, retaining firmware clocks\n");
	return devm_of_clk_add_hw_provider(dev, of_clk_hw_simple_get, gate);
}

static const struct of_device_id mfg_ids[] = {
	{ .compatible = "xiaomi,chopin-mfg" },
	{}
};
MODULE_DEVICE_TABLE(of, mfg_ids);

static struct platform_driver mfg_driver = {
	.probe = chopin_mfg_setup,
	.driver = {
		.name = "chopin-mfg",
		.of_match_table = mfg_ids,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(mfg_driver);
MODULE_DESCRIPTION("Chopin MT6893 firmware-rate MFG gate");
MODULE_LICENSE("GPL");
