// SPDX-License-Identifier: GPL-2.0-only
// MT6893 bring-up. Only own the gates used by the K10A board drivers.
// Top-level muxes and PLL rates remain as set by the boot firmware.
#include <linux/clk-provider.h>
#include <linux/mfd/syscon.h>
#include <linux/regmap.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include "clk-gate.h"
#include "clk-mtk.h"

static const struct mtk_gate_regs bank0 = {
	.set_ofs = 0x80, .clr_ofs = 0x84, .sta_ofs = 0x90,
};

static const struct mtk_gate_regs wrap_c = {
	.set_ofs = 0xe08, .clr_ofs = 0xe04, .sta_ofs = 0xe00,
};

static const struct mtk_gate wrap_c_gates[] = {
	GATE_MTK(0, "chopin_i2c0_wrap", "chopin_i2c0", &wrap_c, 0, &mtk_clk_gate_ops_setclr),
};

static const struct mtk_clk_desc wrap_c_desc = {
	.clks = wrap_c_gates,
	.num_clks = ARRAY_SIZE(wrap_c_gates),
};

/* Original MT6885 IIC north AP wrapper uses the shared I2C0 parent. */
static const struct mtk_gate wrap_n_gates[] = {
	GATE_MTK(0, "chopin_i2c6_wrap", "chopin_i2c0", &wrap_c, 1, &mtk_clk_gate_ops_setclr),
#if IS_ENABLED(CONFIG_I2C_MT65XX)
	GATE_MTK(1, "chopin_i2c5_wrap", "chopin_iic_src", &wrap_c, 0, &mtk_clk_gate_ops_setclr),
#endif
};

static const struct mtk_clk_desc wrap_n_desc = {
	.clks = wrap_n_gates,
	.num_clks = ARRAY_SIZE(wrap_n_gates),
};

#if IS_ENABLED(CONFIG_I2C_MT65XX)
static const struct mtk_gate wrap_s_gates[] = {
	GATE_MTK(0, "chopin_i2c7_wrap", "chopin_iic_src", &wrap_c, 3,
		 &mtk_clk_gate_ops_setclr),
	GATE_MTK(1, "chopin_i2c2_wrap", "chopin_iic_src", &wrap_c, 1,
		 &mtk_clk_gate_ops_setclr),
	GATE_MTK(2, "chopin_i2c4_wrap", "chopin_iic_src", &wrap_c, 2,
		 &mtk_clk_gate_ops_setclr),
	GATE_MTK(3, "chopin_i2c8_wrap", "chopin_iic_src", &wrap_c, 4,
		 &mtk_clk_gate_ops_setclr),
};
static const struct mtk_clk_desc wrap_s_desc = {
	.clks = wrap_s_gates,
	.num_clks = ARRAY_SIZE(wrap_s_gates),
};
static const struct mtk_gate wrap_e_gates[] = {
	GATE_MTK(0, "chopin_i2c9_wrap", "chopin_iic_src", &wrap_c, 1,
		 &mtk_clk_gate_ops_setclr),
};
static const struct mtk_clk_desc wrap_e_desc = {
	.clks = wrap_e_gates,
	.num_clks = ARRAY_SIZE(wrap_e_gates),
};

/* The IIC mux at CLK_CFG_10 is shared with firmware-owned buses.
 * Observe the existing selection. Never change the mux or either PLL.
 */
static int chopin_iic_source(struct device *dev)
{
	static const unsigned long rates[] = { 26000000, 68250000, 124800000 };
	struct clk_hw *clk;
	struct regmap *top;
	unsigned int select;
	int ret;

	top = syscon_regmap_lookup_by_phandle(dev->of_node, "xiaomi,iic-top");
	if (IS_ERR(top))
		return PTR_ERR(top);
	ret = regmap_read(top, 0xb0, &select);
	if (ret)
		return ret;
	select = (select >> 8) & 3;
	if (select >= ARRAY_SIZE(rates))
		return -EINVAL;
	clk = devm_clk_hw_register_fixed_rate(dev, "chopin_iic_src", "chopin_i2c0",
					     0, rates[select]);
	if (IS_ERR(clk))
		return PTR_ERR(clk);
	dev_info(dev, "IIC source %lu Hz (LK mux %u)\n", rates[select], select);
	return 0;
}
#endif

static const struct mtk_gate_regs bank1 = {
	.set_ofs = 0x88, .clr_ofs = 0x8c, .sta_ofs = 0x94,
};

static const struct mtk_gate_regs bank2 = {
	.set_ofs = 0xa4, .clr_ofs = 0xa8, .sta_ofs = 0xac,
};

static const struct mtk_gate_regs bank3 = {
	.set_ofs = 0xc0, .clr_ofs = 0xc4, .sta_ofs = 0xc8,
};

#if IS_ENABLED(CONFIG_MTK_BTIF)
static const struct mtk_gate_regs apdma_bank = {
	.set_ofs = 0xd0, .clr_ofs = 0xd4, .sta_ofs = 0xd8,
};
#endif

#define CHOPIN_GATE(id, name, bit) \
	GATE_MTK(id, name, NULL, &bank2, bit, &mtk_clk_gate_ops_setclr)

static const struct mtk_gate gates[] = {
	CHOPIN_GATE(0, "chopin_ufs", 28),
	CHOPIN_GATE(1, "chopin_unipro", 11),
	CHOPIN_GATE(2, "chopin_ufs_mp", 13),
	CHOPIN_GATE(3, "chopin_ssusb", 1),
	CHOPIN_GATE(4, "chopin_ssusb_xhci", 31),
	GATE_MTK(7, "chopin_spi0", NULL, &bank1, 1, &mtk_clk_gate_ops_setclr),
	GATE_MTK(6, "chopin_i2c0", NULL, &bank0, 11, &mtk_clk_gate_ops_setclr),
	GATE_MTK(5, "chopin_therm", NULL, &bank0, 10, &mtk_clk_gate_ops_setclr),
#if IS_ENABLED(CONFIG_MTK_BTIF)
	GATE_MTK(8, "chopin_btif", NULL, &bank0, 31, &mtk_clk_gate_ops_setclr),
	GATE_MTK(9, "chopin_apdma_ps", NULL, &bank1, 18, &mtk_clk_gate_ops_setclr),
	GATE_MTK(10, "chopin_apdma", "chopin_apdma_ps", &apdma_bank, 31,
		 &mtk_clk_gate_ops_setclr),
#if IS_ENABLED(CONFIG_SND_SOC_MT8192)
	GATE_MTK(11, "infra_ao_audio", NULL, &bank1, 25, &mtk_clk_gate_ops_setclr),
	GATE_MTK(12, "infra_ao_audio26m", "clk26m", &bank2, 4, &mtk_clk_gate_ops_setclr),
	CHOPIN_GATE(13, "chopin_spi1", 6),
	GATE_MTK(14, "chopin_pwm_hclk", NULL, &bank0, 15, &mtk_clk_gate_ops_setclr),
	GATE_MTK(15, "chopin_pwm1", NULL, &bank0, 16, &mtk_clk_gate_ops_setclr),
	GATE_MTK(16, "chopin_pwm", NULL, &bank0, 21, &mtk_clk_gate_ops_setclr),
	CHOPIN_GATE(17, "chopin_spi5", 26),
	/* Modem MD1 CCIF & DPMAIF clock gates (MT6893 infracfg_ao). */
	GATE_MTK(18, "chopin_dpmaif_main", NULL, &bank3, 26, &mtk_clk_gate_ops_setclr),
	CHOPIN_GATE(19, "chopin_dpmaif_blk", 3),
	GATE_MTK(20, "chopin_ccif_ap", NULL, &bank1, 23, &mtk_clk_gate_ops_setclr),
	GATE_MTK(21, "chopin_ccif_md", NULL, &bank1, 26, &mtk_clk_gate_ops_setclr),
	GATE_MTK(22, "chopin_ccif1_ap", NULL, &bank1, 12, &mtk_clk_gate_ops_setclr),
	GATE_MTK(23, "chopin_ccif1_md", NULL, &bank1, 13, &mtk_clk_gate_ops_setclr),
	GATE_MTK(24, "chopin_ccif2_ap", NULL, &bank3, 16, &mtk_clk_gate_ops_setclr),
	GATE_MTK(25, "chopin_ccif2_md", NULL, &bank3, 17, &mtk_clk_gate_ops_setclr),
	GATE_MTK(26, "chopin_ccif4_md", NULL, &bank3, 29, &mtk_clk_gate_ops_setclr),
	GATE_MTK(27, "chopin_ccif5_md", NULL, &bank3, 10, &mtk_clk_gate_ops_setclr),
	/* GCE (0x10228000) clock gates for VCU/VCodec CMDQ mailbox. */
	GATE_MTK(28, "chopin_gce", NULL, &bank0, 8, &mtk_clk_gate_ops_setclr),
	GATE_MTK(29, "chopin_gce_26m", NULL, &bank0, 27, &mtk_clk_gate_ops_setclr),
	GATE_MTK(30, "chopin_gce2", NULL, &bank0, 9, &mtk_clk_gate_ops_setclr),
#endif
#endif
};

static const struct mtk_clk_desc chopin_desc = {
	.clks = gates,
	.num_clks = ARRAY_SIZE(gates),
};

static const struct of_device_id chopin_match[] = {
#if IS_ENABLED(CONFIG_I2C_MT65XX)
	{ .compatible = "xiaomi,chopin-iic-wrap-s", .data = &wrap_s_desc },
	{ .compatible = "xiaomi,chopin-iic-wrap-e", .data = &wrap_e_desc },
#endif
	{ .compatible = "xiaomi,chopin-iic-wrap-n", .data = &wrap_n_desc },
	{ .compatible = "xiaomi,chopin-iic-wrap-c", .data = &wrap_c_desc },
	{ .compatible = "xiaomi,chopin-infracfg-io", .data = &chopin_desc },
	{}
};

static int chopin_clock_probe(struct platform_device *pdev)
{
#if IS_ENABLED(CONFIG_I2C_MT65XX)
	if (of_device_is_compatible(pdev->dev.of_node, "xiaomi,chopin-iic-wrap-s")) {
		int ret = chopin_iic_source(&pdev->dev);

		if (ret)
			return dev_err_probe(&pdev->dev, ret, "IIC mux unavailable\n");
	}
#endif
	return mtk_clk_simple_probe(pdev);
}

static struct platform_driver chopin_io = {
	.probe = chopin_clock_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "chopin-infracfg-io",
		.of_match_table = chopin_match,
	},
};
builtin_platform_driver(chopin_io);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin MT6893 boot clock gates");
