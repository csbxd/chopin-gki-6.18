// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6893 MFG power-domain handoff and full 33-OPP DVFS clock provider for
 * Mali-G77 MC9 on chopin (350 MHz @ 550 mV .. 836 MHz @ 662.5 mV,
 * vsram_others = 750 mV), matching stock 4.14 gpufreq_opp_dump.
 */
#include <linux/bitfield.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>

#define MFG0_PWR_CON	0x308
#define PWR_RST_B	BIT(0)
#define PWR_ISO		BIT(1)
#define PWR_ON		(BIT(2) | BIT(3))
#define PWR_CLK_DIS	BIT(4)
#define PWR_SRAM_PDN	BIT(8)

#define APMIXED_BASE	0x1000c000
#define APMIXED_SIZE	0xe00
#define MFGPLL_CON0	0x268
#define MFGPLL_CON1	0x26c
#define PLL_PCW		GENMASK(21, 0)
#define PLL_POS		GENMASK(26, 24)
#define PLL_CHG		BIT(31)

#define TOPCK_BASE	0x10000000
#define TOPCK_SIZE	0x1000
#define CLK_CFG_UPDATE	0x004
#define CLK_CFG_5	0x060
#define CLK_CFG_5_SET	0x064
#define CLK_CFG_5_CLR	0x068
#define MFG_SEL_SHIFT	8
#define MFG_SEL_MASK	GENMASK(9, 8)
#define MFG_UPD_BIT	BIT(21)

#define MFG_VSRAM_UV	750000
#define MFG_VMAX_UV	900000

struct mfg_opp {
	u32 freq_khz;
	u32 vgpu_uv;
	u8 posdiv; /* register encoding: 2 = /4, 3 = /8 */
};

/* Exact stock 4.14 MT6893/MT6891Z segment_id=1 GPU OPP table (33 steps). */
static const struct mfg_opp mfg_opps[] = {
	{ 350000, 550000, 3 }, { 370000, 556250, 3 }, { 390000, 556250, 2 },
	{ 410000, 562500, 2 }, { 431000, 568750, 2 }, { 451000, 575000, 2 },
	{ 471000, 575000, 2 }, { 492000, 581250, 2 }, { 512000, 581250, 2 },
	{ 532000, 587500, 2 }, { 553000, 587500, 2 }, { 573000, 593750, 2 },
	{ 593000, 593750, 2 }, { 614000, 600000, 2 }, { 634000, 600000, 2 },
	{ 654000, 606250, 2 }, { 675000, 606250, 2 }, { 685000, 612500, 2 },
	{ 695000, 618750, 2 }, { 705000, 625000, 2 }, { 715000, 625000, 2 },
	{ 725000, 631250, 2 }, { 735000, 631250, 2 }, { 745000, 631250, 2 },
	{ 755000, 637500, 2 }, { 765000, 643750, 2 }, { 775000, 643750, 2 },
	{ 785000, 650000, 2 }, { 795000, 650000, 2 }, { 805000, 650000, 2 },
	{ 815000, 656250, 2 }, { 825000, 662500, 2 }, { 836000, 662500, 2 },
};

struct chopin_mfg {
	struct clk_hw hw;
	struct device *dev;
	struct mutex lock;
	void __iomem *apmixed;
	void __iomem *topck;
	struct regulator *sram;
	struct regulator *gpu;
	u32 cur_khz;
	u32 cur_vgpu_uv;
	u32 transitions;
	u32 errors;
};

static const struct mfg_opp *mfg_find_opp(unsigned long rate_hz)
{
	u32 target_khz = clamp_t(u32, DIV_ROUND_CLOSEST_ULL(rate_hz, 1000),
				 mfg_opps[0].freq_khz,
				 mfg_opps[ARRAY_SIZE(mfg_opps) - 1].freq_khz);
	size_t i;

	for (i = 0; i < ARRAY_SIZE(mfg_opps); i++) {
		if (mfg_opps[i].freq_khz >= target_khz)
			return &mfg_opps[i];
	}
	return &mfg_opps[ARRAY_SIZE(mfg_opps) - 1];
}

static u32 mfg_read_khz(struct chopin_mfg *m)
{
	u32 con1 = readl(m->apmixed + MFGPLL_CON1);
	u32 post = FIELD_GET(PLL_POS, con1);
	u32 pcw = FIELD_GET(PLL_PCW, con1);

	if (post > 4 || !(readl(m->apmixed + MFGPLL_CON0) & BIT(0)))
		return 0;
	return DIV_ROUND_CLOSEST_ULL(((u64)pcw * 26000ULL) >> (14 + post), 1000) * 1000;
}

static int mfg_switch_mux(struct chopin_mfg *m, u32 parent)
{
	u32 val;

	writel(MFG_SEL_MASK, m->topck + CLK_CFG_5_CLR);
	if (parent)
		writel((parent << MFG_SEL_SHIFT) & MFG_SEL_MASK, m->topck + CLK_CFG_5_SET);
	writel(MFG_UPD_BIT, m->topck + CLK_CFG_UPDATE);
	return readl_poll_timeout_atomic(m->topck + CLK_CFG_UPDATE, val,
					 !(val & MFG_UPD_BIT), 2, 1000);
}

static unsigned long chopin_mfg_recalc_rate(struct clk_hw *hw, unsigned long parent_rate)
{
	struct chopin_mfg *m = container_of(hw, struct chopin_mfg, hw);
	u32 khz = mfg_read_khz(m);

	return (unsigned long)(khz ? khz : m->cur_khz) * 1000UL;
}

static long chopin_mfg_round_rate(struct clk_hw *hw, unsigned long rate,
				  unsigned long *parent_rate)
{
	return (long)mfg_find_opp(rate)->freq_khz * 1000L;
}

static int chopin_mfg_set_rate(struct clk_hw *hw, unsigned long rate,
			       unsigned long parent_rate)
{
	struct chopin_mfg *m = container_of(hw, struct chopin_mfg, hw);
	const struct mfg_opp *opp = mfg_find_opp(rate);
	u32 saved, next, pcw, actual;
	unsigned long flags;
	int ret;

	guard(mutex)(&m->lock);
	if (opp->freq_khz == m->cur_khz && opp->vgpu_uv == m->cur_vgpu_uv)
		return 0;

	/* Raise vgpu11 before raising MFGPLL frequency. */
	if (opp->vgpu_uv > m->cur_vgpu_uv) {
		ret = regulator_set_voltage(m->gpu, opp->vgpu_uv, MFG_VMAX_UV);
		if (ret) {
			m->errors++;
			return ret;
		}
		usleep_range(40, 60);
		m->cur_vgpu_uv = opp->vgpu_uv;
	}

	if (opp->freq_khz != m->cur_khz) {
		pcw = div_u64((u64)opp->freq_khz << (14 + opp->posdiv), 26000);
		saved = readl(m->apmixed + MFGPLL_CON1);
		next = (saved & ~(PLL_PCW | PLL_POS | PLL_CHG)) |
		       FIELD_PREP(PLL_POS, opp->posdiv) | FIELD_PREP(PLL_PCW, pcw);

		/* Glitchless hop: bypass mfg_sel to clk26m while MFGPLL relocks. */
		local_irq_save(flags);
		ret = mfg_switch_mux(m, 0);
		if (!ret) {
			writel(next, m->apmixed + MFGPLL_CON1);
			writel(next | PLL_CHG, m->apmixed + MFGPLL_CON1);
			udelay(25);
			if ((readl(m->apmixed + MFGPLL_CON1) ^ next) & (PLL_PCW | PLL_POS)) {
				writel(saved & ~PLL_CHG, m->apmixed + MFGPLL_CON1);
				writel(saved | PLL_CHG, m->apmixed + MFGPLL_CON1);
				udelay(25);
				ret = -EIO;
			}
		}
		if (mfg_switch_mux(m, 1))
			ret = -EIO;
		local_irq_restore(flags);

		actual = mfg_read_khz(m);
		if (ret || actual != opp->freq_khz) {
			m->errors++;
			return ret ?: -EIO;
		}
		m->cur_khz = actual;
		m->transitions++;
	}

	/* Lower vgpu11 only after frequency is already committed. */
	if (opp->vgpu_uv < m->cur_vgpu_uv) {
		ret = regulator_set_voltage(m->gpu, opp->vgpu_uv, MFG_VMAX_UV);
		if (!ret)
			m->cur_vgpu_uv = opp->vgpu_uv;
		else
			m->errors++;
	}
	return 0;
}

static const struct clk_ops chopin_mfg_ops = {
	.recalc_rate = chopin_mfg_recalc_rate,
	.round_rate = chopin_mfg_round_rate,
	.set_rate = chopin_mfg_set_rate,
};

static ssize_t status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_mfg *m = dev_get_drvdata(dev);
	u32 sel;

	guard(mutex)(&m->lock);
	sel = FIELD_GET(MFG_SEL_MASK, readl(m->topck + CLK_CFG_5));
	return sysfs_emit(buf, "freq_khz=%u vgpu_uv=%u vsram_uv=%u sel=%u transitions=%u errors=%u\n",
			  mfg_read_khz(m), m->cur_vgpu_uv, MFG_VSRAM_UV,
			  sel, m->transitions, m->errors);
}
static DEVICE_ATTR_RO(status);
static struct attribute *mfg_attrs[] = { &dev_attr_status.attr, NULL };
ATTRIBUTE_GROUPS(mfg);

static int chopin_mfg_setup(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *node;
	struct resource spm, *res;
	struct chopin_mfg *m;
	struct clk_init_data init = {
		.name = "chopin-mfg-dvfs",
		.ops = &chopin_mfg_ops,
		.flags = CLK_GET_RATE_NOCACHE,
	};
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

	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->dev = dev;
	mutex_init(&m->lock);
	m->apmixed = devm_ioremap(dev, APMIXED_BASE, APMIXED_SIZE);
	m->topck = devm_ioremap(dev, TOPCK_BASE, TOPCK_SIZE);
	if (!m->apmixed || !m->topck)
		return -ENOMEM;

	m->sram = devm_regulator_get(dev, "sram");
	if (IS_ERR(m->sram))
		return dev_err_probe(dev, PTR_ERR(m->sram), "SRAM rail\n");
	m->gpu = devm_regulator_get(dev, "core");
	if (IS_ERR(m->gpu))
		return dev_err_probe(dev, PTR_ERR(m->gpu), "MFG rail\n");

	ret = regulator_set_voltage(m->sram, MFG_VSRAM_UV, MFG_VMAX_UV);
	if (ret)
		return dev_err_probe(dev, ret, "set vsram_others\n");
	ret = regulator_enable(m->sram);
	if (ret)
		return ret;
	ret = regulator_enable(m->gpu);
	if (ret) {
		regulator_disable(m->sram);
		return ret;
	}
	dev_set_drvdata(dev, m);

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

	m->cur_khz = mfg_read_khz(m) ?: 350000;
	ret = regulator_get_voltage(m->gpu);
	m->cur_vgpu_uv = ret > 0 ? ret : 750000;
	m->hw.init = &init;
	ret = devm_clk_hw_register(dev, &m->hw);
	if (ret)
		return ret;
	dev_info(dev, "MFG DVFS ready (%u kHz..%u kHz, initial=%u kHz vgpu=%u uV)\n",
		 mfg_opps[0].freq_khz, mfg_opps[ARRAY_SIZE(mfg_opps) - 1].freq_khz,
		 m->cur_khz, m->cur_vgpu_uv);
	return devm_of_clk_add_hw_provider(dev, of_clk_hw_simple_get, &m->hw);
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
		.dev_groups = mfg_groups,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(mfg_driver);
MODULE_DESCRIPTION("Chopin MT6893 MFG DVFS clock provider (350..836 MHz)");
MODULE_LICENSE("GPL");
