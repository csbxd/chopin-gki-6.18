// SPDX-License-Identifier: GPL-2.0-only
// MT6893 bring-up. Only own the gates used by UFS, USB, LVTS, I2C and SPI0.
// Top-level muxes and PLL rates remain as set by the boot firmware.
#include <linux/clk-provider.h>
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
};

static const struct mtk_clk_desc wrap_n_desc = {
	.clks = wrap_n_gates,
	.num_clks = ARRAY_SIZE(wrap_n_gates),
};

static const struct mtk_gate_regs bank1 = {
	.set_ofs = 0x88, .clr_ofs = 0x8c, .sta_ofs = 0x94,
};

static const struct mtk_gate_regs bank2 = {
	.set_ofs = 0xa4, .clr_ofs = 0xa8, .sta_ofs = 0xac,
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
#endif
#endif
};

static const struct mtk_clk_desc chopin_desc = {
	.clks = gates,
	.num_clks = ARRAY_SIZE(gates),
};

static const struct of_device_id chopin_match[] = {
	{ .compatible = "xiaomi,chopin-iic-wrap-n", .data = &wrap_n_desc },
	{ .compatible = "xiaomi,chopin-iic-wrap-c", .data = &wrap_c_desc },
	{ .compatible = "xiaomi,chopin-infracfg-io", .data = &chopin_desc },
	{}
};

static struct platform_driver chopin_io = {
	.probe = mtk_clk_simple_probe,
	.remove = mtk_clk_simple_remove,
	.driver = {
		.name = "chopin-infracfg-io",
		.of_match_table = chopin_match,
	},
};
builtin_platform_driver(chopin_io);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin MT6893 boot clock gates");
