// SPDX-License-Identifier: GPL-2.0
// MT6885 adsp_clk.c and clk-mt6885-pg.c, Copyright (c) 2019 MediaTek Inc.
// ADSP uses SRAM retention (ack bit 13), not the power-down handshake.
#include <linux/clk.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include "adsp_clk.h"

#define ADSP_CON 0x358
#define ADSP_STATUS BIT(22)
#define ADSP_PROT BIT(3)
#define SLEEP_ACK BIT(13)
#define SLEEP_B BIT(9)
#define ISOINT_B BIT(6)
#define CKISO BIT(5)
#define CLK_DIS BIT(4)
#define PWR_ON2 BIT(3)
#define PWR_ON1 BIT(2)
#define ISO BIT(1)
#define RESET_B BIT(0)

static struct regmap *spm, *infra;
static struct clk *mux, *ref, *pll;
void __iomem *adsp_clk_cg;
static DEFINE_MUTEX(power_lock);
static unsigned int users;

static int status(bool on)
{
	u32 val;
	int ret;

	ret = regmap_read_poll_timeout(spm, 0x16c, val,
				       !!(val & ADSP_STATUS) == on, 5, 10000);
	if (ret)
		return ret;
	return regmap_read_poll_timeout(spm, 0x170, val,
					!!(val & ADSP_STATUS) == on, 5, 10000);
}

static int dormant(bool on)
{
	u32 v;
	int ret;

#define STEP(expr) do { ret = (expr); if (ret) return ret; } while (0)
#define SET(mask) STEP(regmap_set_bits(spm, ADSP_CON, mask))
#define CLEAR(mask) STEP(regmap_clear_bits(spm, ADSP_CON, mask))
	STEP(regmap_write(spm, 0, 0x0b160001));
	if (on) {
		SET(PWR_ON1);
		SET(PWR_ON2);
		STEP(status(true));
		CLEAR(CLK_DIS);
		CLEAR(ISO);
		SET(RESET_B);
		SET(SLEEP_B);
		STEP(regmap_read_poll_timeout(spm, ADSP_CON, v, v & SLEEP_ACK, 5, 10000));
		udelay(1);
		SET(ISOINT_B);
		udelay(1);
		CLEAR(CKISO);
		return regmap_write(infra, 0x718, ADSP_PROT);
	}
	STEP(regmap_write(infra, 0x714, ADSP_PROT));
	STEP(regmap_read_poll_timeout(infra, 0x724, v, v & ADSP_PROT, 5, 10000));
	SET(CKISO);
	CLEAR(ISOINT_B);
	udelay(1);
	CLEAR(SLEEP_B);
	STEP(regmap_read_poll_timeout(spm, ADSP_CON, v, !(v & SLEEP_ACK), 5, 10000));
	SET(ISO);
	SET(CLK_DIS);
	CLEAR(RESET_B);
	CLEAR(PWR_ON1);
	CLEAR(PWR_ON2);
	STEP(status(false));
	STEP(regmap_read(spm, ADSP_CON, &v));
	return (v & 0x3ff) == 0x32 ? 0 : -EIO;
#undef CLEAR
#undef SET
#undef STEP
}

int adsp_clk_device_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;

	spm = syscon_regmap_lookup_by_phandle(dev->of_node, "xiaomi,spm");
	if (IS_ERR(spm))
		return PTR_ERR(spm);
	infra = syscon_regmap_lookup_by_phandle(dev->of_node, "xiaomi,infra");
	if (IS_ERR(infra))
		return PTR_ERR(infra);
	adsp_clk_cg = devm_platform_ioremap_resource_byname(pdev, "clock_cg");
	if (IS_ERR(adsp_clk_cg))
		return PTR_ERR(adsp_clk_cg);
	mux = devm_clk_get(dev, "clk_top_adsp_sel");
	ref = devm_clk_get(dev, "clk_top_clk26m");
	pll = devm_clk_get(dev, "clk_top_adsppll");
	return PTR_ERR_OR_ZERO(mux) ?: PTR_ERR_OR_ZERO(ref) ?: PTR_ERR_OR_ZERO(pll);
}

int adsp_enable_clock(void)
{
	int ret;

	guard(mutex)(&power_lock);
	if (users) {
		users++;
		return 0;
	}
	ret = dormant(true);
	if (ret)
		return ret;
	ret = clk_prepare_enable(mux);
	if (ret) {
		dormant(false);
		return ret;
	}
	writel(readl(adsp_clk_cg) & ~BIT(0), adsp_clk_cg);
	users = 1;
	return 0;
}

void adsp_disable_clock(void)
{
	int ret;

	guard(mutex)(&power_lock);
	if (!users || --users)
		return;
	writel(readl(adsp_clk_cg) | BIT(0), adsp_clk_cg);
	clk_disable_unprepare(mux);
	ret = dormant(false);
	if (ret)
		pr_err("chopin: ADSP retention or idle status failed: %d\n", ret);
}

int adsp_set_top_mux(enum adsp_clk clk)
{
	return clk_set_parent(mux, clk == CLK_TOP_ADSPPLL ? pll : ref);
}

void adsp_set_clock_freq(enum adsp_clk clk)
{
	if (adsp_set_top_mux(clk))
		pr_err("chopin: ADSP parent change failed\n");
}
