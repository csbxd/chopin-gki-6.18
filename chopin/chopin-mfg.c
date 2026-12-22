// SPDX-License-Identifier: GPL-2.0-only
/* MT6893 Mali-G77 MC9. The stock scpsys node is a legacy clock provider,
 * with no genpd children. Serialize all seven domains, clocks and supplies.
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
#define PWR_ON		BIT(2)
#define PWR_ON_2ND	BIT(3)
#define PWR_CLK_DIS	BIT(4)
#define PWR_SRAM_PDN	BIT(8)
#define PWR_SRAM_ACK	BIT(12)
#define PWR_STATUS	0x16c
#define PWR_STATUS_2ND	0x170
#define MFG_DOMAINS	7

#define TOPCKGEN_BASE	0x10000000
#define TOPCKGEN_SIZE	0x100
/* mt6885-clk.h / clk-mt6885.c TOP_MUX_MFG, also used on MT6893. */
#define CLK_CFG_UPDATE	0x004
#define MFG_UPDATE	BIT(21)
#define CLK_CFG_5	0x060
#define CLK_CFG_5_SET	0x064
#define CLK_CFG_5_CLR	0x068
#define MFG_SEL		GENMASK(9, 8)
#define MFG_PDN		BIT(15)
#define MFG_PLL		1
#define MFG_PARK	3 /* mainpll_d5_d2, the board's clk_sub_parent */

#define APMIXED_BASE	0x1000c000
#define APMIXED_SIZE	0xe00
#define MFGPLL_CON0	0x268
#define MFGPLL_CON1	0x26c
#define MFGPLL_CON3	0x274
#define PLL_PCW		GENMASK(21, 0)
#define PLL_POS		GENMASK(26, 24)
#define PLL_CHG		BIT(31)

/* MT6893/MT8192 FHCTL_PLLFH_V2 block at 0x1000ce00, FH_MFGPLL = 6, off = 0xb4 */
#define FHCTL_BASE	0x1000ce00
#define FHCTL_SIZE	0x200
#define FHCTL_HP_EN	0x000
#define FHCTL_CLK_CON	0x008
#define FHCTL_RST_CON	0x00c
#define FHCTL_SLOPE0	0x010
#define FHCTL_SLOPE1	0x014
#define FH_MFG_ID	6
#define FH_MFG_BASE	0x0b4
#define FH_CFG		(FH_MFG_BASE + 0x00)
#define FH_DDS		(FH_MFG_BASE + 0x08)
#define FH_DVFS		(FH_MFG_BASE + 0x0c)
#define FH_MON		(FH_MFG_BASE + 0x10)
#define FH_SLOPE_VAL	0x06003c97
#define FH_SFSTRX_EN	BIT(2)
#define FH_FHCTLX_EN	BIT(0)
#define FH_TGL_ORG	BIT(31)
#define FH_DVFS_TRI	BIT(31)

struct mfg_opp {
	u32 freq_khz;
	u32 vgpu_uv;
	u8 posdiv; /* register encoding: 2 = /4, 3 = /8 */
};

/* Measured 4.14 segment 1 gpufreq_opp_dump, VSRAM_GPU = 750 mV. */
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
	void __iomem *base, *power, *infra;
	unsigned int users, on_count, off_count;
	bool powered, sram_on, gpu_on;
	void __iomem *topckgen;
	void __iomem *apmixed;
	void __iomem *fhctl;
	struct regulator *sram;
	struct regulator *gpu;
	u32 cur_khz;
	u32 cur_uv;
	u32 transitions;
	u32 errors;
};

static DEFINE_MUTEX(mfg_lock);
static struct chopin_mfg *mfg_provider;

/* The counter readers can run under the Mali hardware spinlock. */
static u32 live_khz, live_uv;

int chopin_mfg_power_on(void);
int chopin_mfg_power_off(void);
u32 chopin_mfg_get_cur_freq(void);
u32 chopin_mfg_get_cur_volt(void);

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
	u32 pcw;

	if (post > 4 || !(readl(m->apmixed + MFGPLL_CON0) & BIT(0)))
		return 0;
	if (m->fhctl && (readl(m->fhctl + FHCTL_HP_EN) & BIT(FH_MFG_ID)))
		pcw = FIELD_GET(PLL_PCW, readl(m->fhctl + FH_MON));
	else
		pcw = FIELD_GET(PLL_PCW, con1);
	return DIV_ROUND_CLOSEST_ULL(((u64)pcw * 26000ULL) >> (14 + post), 1000) * 1000;
}

static void mfg_fhctl_init(struct chopin_mfg *m)
{
	u32 bit = BIT(FH_MFG_ID);

	writel(readl(m->fhctl + FHCTL_CLK_CON) | bit, m->fhctl + FHCTL_CLK_CON);
	writel(readl(m->fhctl + FHCTL_RST_CON) & ~bit, m->fhctl + FHCTL_RST_CON);
	writel(readl(m->fhctl + FHCTL_RST_CON) | bit, m->fhctl + FHCTL_RST_CON);
	writel(0, m->fhctl + FH_CFG);
	writel(0, m->fhctl + FH_DDS);
	writel(0, m->fhctl + FH_DVFS);
	writel(FH_SLOPE_VAL, m->fhctl + FHCTL_SLOPE0);
	writel(FH_SLOPE_VAL, m->fhctl + FHCTL_SLOPE1);
}

static void fhctl_hp_en_update(void __iomem *fhctl, u32 bit, bool set)
{
	u32 val = readl(fhctl + FHCTL_HP_EN);

	writel(set ? (val | bit) : (val & ~bit), fhctl + FHCTL_HP_EN);
}

static void update_bits(void __iomem *reg, u32 clear, u32 set)
{
	writel((readl(reg) & ~clear) | set, reg);
}

static int mfg_mux(struct chopin_mfg *m, u32 parent)
{
	u32 val;

	writel(MFG_SEL | MFG_PDN, m->topckgen + CLK_CFG_5_CLR);
	writel(FIELD_PREP(MFG_SEL, parent), m->topckgen + CLK_CFG_5_SET);
	writel(MFG_UPDATE, m->topckgen + CLK_CFG_UPDATE);
	udelay(1);
	return readl_poll_timeout_atomic(m->topckgen + CLK_CFG_5, val,
					 !(val & MFG_PDN) && FIELD_GET(MFG_SEL, val) == parent,
					 1, 100);
}

static int mfg_pll_power(struct chopin_mfg *m, bool on)
{
	void __iomem *con0 = m->apmixed + MFGPLL_CON0;
	void __iomem *con3 = m->apmixed + MFGPLL_CON3;
	u32 val;

	if (on) {
		update_bits(con3, 0, BIT(0));
		udelay(1);
		update_bits(con3, BIT(1), 0);
		udelay(1);
		update_bits(con0, 0, BIT(0));
		udelay(20);
	} else {
		fhctl_hp_en_update(m->fhctl, BIT(FH_MFG_ID), false);
		update_bits(con0, BIT(0), 0);
		update_bits(con3, 0, BIT(1));
		update_bits(con3, BIT(0), 0);
	}
	return readl_poll_timeout_atomic(con0, val, !!(val & BIT(0)) == on &&
					 (readl(con3) & GENMASK(1, 0)) ==
					 (on ? BIT(0) : BIT(1)), 1, 100);
}

static int mfg_set_vgpu(struct chopin_mfg *m, u32 uv)
{
	int ret;

	ret = regulator_set_voltage(m->gpu, uv, uv);
	if (ret)
		return ret;
	ret = regulator_get_voltage(m->gpu);
	if (ret != uv)
		return ret < 0 ? ret : -EIO;
	m->cur_uv = uv;
	if (m->powered)
		WRITE_ONCE(live_uv, uv);
	return 0;
}

static int mfg_fhctl_hop(struct chopin_mfg *m, u32 new_dds)
{
	u32 mon_dds = 0;
	int ret;

	/* Never pulse PLL_CHG while the GPU is clocked from MFGPLL.
	 * Same-divider changes use only the live FHCTL DDS.
	 */
	if (!(readl(m->fhctl + FHCTL_HP_EN) & BIT(FH_MFG_ID))) {
		u32 cur_con1 = readl(m->apmixed + MFGPLL_CON1);

		writel(0, m->fhctl + FH_DVFS);
		writel((cur_con1 & PLL_PCW) | FH_TGL_ORG, m->fhctl + FH_DDS);
		writel(readl(m->fhctl + FH_CFG) | FH_SFSTRX_EN | FH_FHCTLX_EN,
		       m->fhctl + FH_CFG);
		fhctl_hp_en_update(m->fhctl, BIT(FH_MFG_ID), true);
	}
	writel(new_dds | FH_DVFS_TRI, m->fhctl + FH_DVFS);
	ret = readl_poll_timeout_atomic(m->fhctl + FH_MON, mon_dds,
					(mon_dds & PLL_PCW) == new_dds, 2, 10000);
	return ret;
}

/* Only write PCW_CHG after the mainpll parent is selected. FHCTL owns
 * the live DDS between hops, so capture MON, not the stale CON1 PCW.
 */
static int mfg_program_parked(struct chopin_mfg *m, const struct mfg_opp *opp)
{
	void __iomem *reg = m->apmixed + MFGPLL_CON1;
	u32 old = readl(reg), pcw, next;
	int ret;

	if (readl(m->fhctl + FHCTL_HP_EN) & BIT(FH_MFG_ID))
		old = (old & ~PLL_PCW) | (readl(m->fhctl + FH_MON) & PLL_PCW);
	ret = mfg_mux(m, MFG_PARK);
	if (ret)
		return ret;
	fhctl_hp_en_update(m->fhctl, BIT(FH_MFG_ID), false);
	writel(0, m->fhctl + FH_CFG);
	pcw = DIV_ROUND_CLOSEST_ULL((u64)opp->freq_khz << (14 + opp->posdiv), 26000);
	next = (old & ~(PLL_PCW | PLL_POS)) | FIELD_PREP(PLL_POS, opp->posdiv) | pcw;
	writel(next | PLL_CHG, reg);
	udelay(20);
	if (mfg_read_khz(m) != opp->freq_khz) {
		/* After power loss the saved CON1 may exceed the restored
		 * voltage. Stay parked unless we know the old OPP was live.
		 */
		if (!m->powered)
			return -EIO;
		writel(old | PLL_CHG, reg);
		udelay(20);
		ret = -EIO;
	}
	if (mfg_mux(m, MFG_PLL))
		return -EIO;
	return ret;
}

static unsigned long chopin_mfg_recalc_rate(struct clk_hw *hw, unsigned long parent_rate)
{
	struct chopin_mfg *m = container_of(hw, struct chopin_mfg, hw);

	/* CCF needs the requested rate even while the physical PLL is off. */
	return (unsigned long)READ_ONCE(m->cur_khz) * 1000UL;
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
	u32 pcw, pos;
	int ret;

	guard(mutex)(&mfg_lock);
	if (!m->powered) {
		WRITE_ONCE(m->cur_khz, opp->freq_khz);
		return 0;
	}
	/* A failed voltage write may have reached the buck despite a
	 * missing acknowledgment. Never trust a stale high cached value.
	 */
	ret = regulator_get_voltage(m->gpu);
	if (ret <= 0) {
		ret = ret ?: -EIO;
		goto error;
	}
	m->cur_uv = ret;
	if (opp->vgpu_uv > m->cur_uv) {
		ret = mfg_set_vgpu(m, opp->vgpu_uv);
		if (ret)
			goto error;
	}
	pos = FIELD_GET(PLL_POS, readl(m->apmixed + MFGPLL_CON1));
	if (pos != opp->posdiv ||
	    FIELD_GET(MFG_SEL, readl(m->topckgen + CLK_CFG_5)) != MFG_PLL) {
		ret = mfg_program_parked(m, opp);
	} else {
		pcw = DIV_ROUND_CLOSEST_ULL((u64)opp->freq_khz << (14 + pos), 26000);
		ret = mfg_fhctl_hop(m, pcw);
	}
	if (ret || mfg_read_khz(m) != opp->freq_khz) {
		ret = ret ?: -EIO;
		goto error;
	}
	WRITE_ONCE(m->cur_khz, opp->freq_khz);
	WRITE_ONCE(live_khz, m->cur_khz);
	m->transitions++;
	if (opp->vgpu_uv < m->cur_uv) {
		ret = mfg_set_vgpu(m, opp->vgpu_uv);
		if (ret)
			goto error;
	}
	return 0;
error:
	m->errors++;
	dev_err_ratelimited(m->dev, "OPP %u kHz failed: %d\n", opp->freq_khz, ret);
	return ret;
}

static const struct clk_ops chopin_mfg_ops = {
	.recalc_rate = chopin_mfg_recalc_rate,
	.round_rate = chopin_mfg_round_rate,
	.set_rate = chopin_mfg_set_rate,
};

/* MFG1 bus protection from clk-mt6885-pg.c. The first two fences
 * surround the three second-stage fences on power-up.
 */
static const struct {
	u16 set, clr, status;
	u32 mask;
} mfg_fences[] = {
	{ 0x2a8, 0x2ac, 0x258, GENMASK(21, 19) },
	{ 0x714, 0x718, 0x724, GENMASK(6, 5) },
	{ 0x2a0, 0x2a4, 0x228, GENMASK(22, 21) },
	{ 0x714, 0x718, 0x724, BIT(7) },
	{ 0xbb8, 0xbbc, 0xbc4, BIT(19) | BIT(17) },
};

static int mfg_bus_protect(struct chopin_mfg *m, bool set)
{
	static const u8 release[] = { 2, 3, 4, 0, 1 };
	u32 val;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(mfg_fences); i++) {
		const typeof(*mfg_fences) *f = &mfg_fences[set ? i : release[i]];

		writel(f->mask, m->infra + (set ? f->set : f->clr));
		if (set) {
			ret = readl_poll_timeout(m->infra + f->status, val,
						 (val & f->mask) == f->mask, 5, 5000);
			if (ret)
				return ret;
		}
	}
	return 0;
}

static int mfg_domain(struct chopin_mfg *m, int id, bool on)
{
	void __iomem *reg = m->power + MFG0_PWR_CON + 4 * id;
	u32 mask = BIT(2 + id), val, want = on ? mask : 0;
	int ret;

	writel(0x0b160001, m->power);
	if (on) {
		update_bits(reg, 0, PWR_ON);
		update_bits(reg, 0, PWR_ON_2ND);
	} else {
		if (id == 1) {
			ret = mfg_bus_protect(m, true);
			if (ret)
				return ret;
		}
		update_bits(reg, 0, PWR_SRAM_PDN);
		ret = readl_poll_timeout(reg, val, val & PWR_SRAM_ACK, 5, 5000);
		if (ret)
			return ret;
		update_bits(reg, 0, PWR_ISO);
		update_bits(reg, 0, PWR_CLK_DIS);
		update_bits(reg, PWR_RST_B, 0);
		update_bits(reg, PWR_ON, 0);
		update_bits(reg, PWR_ON_2ND, 0);
	}
	ret = readl_poll_timeout(m->power + PWR_STATUS, val, (val & mask) == want &&
				 (readl(m->power + PWR_STATUS_2ND) & mask) == want, 5, 5000);
	if (ret || !on)
		return ret;
	update_bits(reg, PWR_CLK_DIS, 0);
	update_bits(reg, PWR_ISO, 0);
	update_bits(reg, 0, PWR_RST_B);
	update_bits(reg, PWR_SRAM_PDN, 0);
	ret = readl_poll_timeout(reg, val, !(val & PWR_SRAM_ACK), 5, 5000);
	if (!ret && id == 1)
		ret = mfg_bus_protect(m, false);
	return ret;
}

static int mfg_gate(struct chopin_mfg *m, bool gate)
{
	u32 val;

	writel(BIT(0), m->base + (gate ? 0x004 : 0x008));
	return readl_poll_timeout(m->base, val, !!(val & BIT(0)) == gate, 5, 5000);
}

static void mfg_external_cg_control(struct chopin_mfg *m)
{
	update_bits(m->base + 0x020, 0, GENMASK(25, 22));
	update_bits(m->base + 0x02c, 0, GENMASK(15, 12));
	update_bits(m->base + 0x0b0, GENMASK(10, 9), 0);
	update_bits(m->base + 0x0b4, 0, BIT(4));
	update_bits(m->base + 0x0b0, BIT(19) | BIT(8), 0);
	update_bits(m->base + 0x024, 0, BIT(0));
}

static int mfg_check_bus_idle(struct chopin_mfg *m)
{
	u32 val;

	writel(1, m->base + 0x0b4);
	writel(3, m->base + 0x170);
	return readl_poll_timeout(m->base + 0x178, val, val & BIT(2), 5, 5000);
}

/* Only drop a supply after its dependent stage is known to be off. */
static int mfg_disable_rails(struct chopin_mfg *m)
{
	int ret;

	/* This also covers early failures during a live bootloader handoff. */
	if ((readl(m->power + PWR_STATUS) | readl(m->power + PWR_STATUS_2ND)) &
	    GENMASK(8, 2))
		return -EBUSY;

	if (m->gpu_on) {
		ret = regulator_disable(m->gpu);
		if (ret)
			return ret;
		m->gpu_on = false;
		m->cur_uv = 0;
		WRITE_ONCE(live_uv, 0);
	}
	if (m->sram_on) {
		ret = regulator_disable(m->sram);
		if (ret)
			return ret;
		m->sram_on = false;
	}
	return 0;
}

static int mfg_domains_on(struct chopin_mfg *m, int first)
{
	int i, ret;

	for (i = first; i < MFG_DOMAINS; i++) {
		ret = mfg_domain(m, i, true);
		if (ret)
			return ret;
	}
	ret = mfg_gate(m, false);
	if (!ret)
		mfg_external_cg_control(m);
	return ret;
}

static int mfg_stop(struct chopin_mfg *m);

static int mfg_start(struct chopin_mfg *m)
{
	const struct mfg_opp *opp = mfg_find_opp((unsigned long)m->cur_khz * 1000);
	int ret;

	if (!m->sram_on) {
		ret = regulator_set_voltage(m->sram, 750000, 750000);
		if (ret)
			return ret;
		ret = regulator_enable(m->sram);
		if (ret)
			return ret;
		m->sram_on = true;
	}
	if (regulator_get_voltage(m->sram) != 750000) {
		ret = -EIO;
		goto disable;
	}
	/* Cover an unknown bootloader PLL until the first parking switch. */
	ret = mfg_set_vgpu(m, m->on_count ? opp->vgpu_uv : 750000);
	if (ret)
		goto disable;
	if (!m->gpu_on) {
		ret = regulator_enable(m->gpu);
		if (ret)
			goto disable;
		m->gpu_on = true;
	}
	if (regulator_get_voltage(m->gpu) != m->cur_uv) {
		ret = -EIO;
		goto disable;
	}
	ret = mfg_mux(m, MFG_PARK);
	if (ret)
		goto disable;
	ret = mfg_pll_power(m, true);
	if (ret)
		return ret;
	fhctl_hp_en_update(m->fhctl, BIT(FH_MFG_ID), false);
	mfg_fhctl_init(m);
	/* Keep the fabric on the slower parking parent until CG is live. */
	ret = mfg_domains_on(m, 0);
	if (ret) {
		/* A partial MTCMOS handshake cannot establish that the GPU
		 * is safe to access or that the parent rails can be removed.
		 */
		dev_err(m->dev, "MFG domain timeout, retaining supplies: %d\n", ret);
		return ret;
	}
	ret = mfg_program_parked(m, opp);
	if (ret)
		goto stop;
	if (m->cur_uv != opp->vgpu_uv) {
		ret = mfg_set_vgpu(m, opp->vgpu_uv);
		if (ret)
			goto stop;
	}
	writel(3, m->base + 0x130);
	m->powered = true;
	m->on_count++;
	WRITE_ONCE(live_khz, m->cur_khz);
	WRITE_ONCE(live_uv, m->cur_uv);
	return 0;
stop:
	if (mfg_stop(m))
		dev_err(m->dev, "could not unwind failed MFG start\n");
	return ret;
disable:
	/* An enable timeout may leave VGPU live. Retain SRAM in that case. */
	if (!m->gpu_on && regulator_is_enabled(m->gpu) != 0)
		return ret;
	if (mfg_disable_rails(m))
		dev_err(m->dev, "could not release MFG supplies\n");
	return ret;
}

static int mfg_stop(struct chopin_mfg *m)
{
	u32 qchannel = readl(m->base + 0x0b4);
	u32 debug = readl(m->base + 0x170);
	int ret, i = MFG_DOMAINS;

	ret = mfg_check_bus_idle(m);
	if (ret)
		goto restore;
	ret = mfg_gate(m, true);
	if (ret)
		goto rollback;
	for (i = MFG_DOMAINS - 1; i >= 0; i--) {
		ret = mfg_domain(m, i, false);
		if (ret)
			goto rollback;
	}
	m->powered = false;
	WRITE_ONCE(live_khz, 0);
	writel(MFG_PDN, m->topckgen + CLK_CFG_5_SET);
	writel(MFG_UPDATE, m->topckgen + CLK_CFG_UPDATE);
	ret = mfg_pll_power(m, false);
	if (!ret)
		ret = mfg_disable_rails(m);
	if (!ret)
		m->off_count++;
	return ret;

rollback:
	/* Runtime-off is void in kbase. Recover a usable device if possible
	 * and never cut PLL or rails underneath an unacknowledged domain.
	 */
	if (mfg_domains_on(m, i)) {
		m->powered = false;
		WRITE_ONCE(live_khz, 0);
		return -EIO;
	}
	writel(3, m->base + 0x130);
restore:
	writel(qchannel, m->base + 0x0b4);
	writel(debug, m->base + 0x170);
	return ret;
}

int chopin_mfg_power_on(void)
{
	struct chopin_mfg *m;
	int ret;

	guard(mutex)(&mfg_lock);
	m = mfg_provider;
	if (!m)
		return -EPROBE_DEFER;
	if (!m->powered) {
		ret = mfg_start(m);
		if (ret) {
			m->errors++;
			return ret;
		}
	}
	m->users++;
	return 0;
}
EXPORT_SYMBOL_GPL(chopin_mfg_power_on);

int chopin_mfg_power_off(void)
{
	struct chopin_mfg *m;
	int ret;

	guard(mutex)(&mfg_lock);
	m = mfg_provider;
	if (!m || !m->users)
		return -EINVAL;
	if (--m->users)
		return 0;
	ret = mfg_stop(m);
	if (ret)
		m->errors++;
	return ret;
}
EXPORT_SYMBOL_GPL(chopin_mfg_power_off);

u32 chopin_mfg_get_cur_freq(void)
{
	return READ_ONCE(live_khz);
}
EXPORT_SYMBOL_GPL(chopin_mfg_get_cur_freq);

u32 chopin_mfg_get_cur_volt(void)
{
	return READ_ONCE(live_uv);
}
EXPORT_SYMBOL_GPL(chopin_mfg_get_cur_volt);

static ssize_t status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_mfg *m = dev_get_drvdata(dev);
	u32 cfg5;

	guard(mutex)(&mfg_lock);
	cfg5 = readl(m->topckgen + CLK_CFG_5);
	return sysfs_emit(buf, "power_on=%u off_count=%u on_count=%u freq_khz=%u vgpu_uv=%u users=%u mfg_sel=%lu cfg5=0x%x transitions=%u errors=%u\n",
			  m->powered, m->off_count, m->on_count,
			  m->powered ? mfg_read_khz(m) : 0, m->cur_uv, m->users,
			  FIELD_GET(MFG_SEL, cfg5), cfg5, m->transitions, m->errors);
}
static DEVICE_ATTR_RO(status);
static struct attribute *mfg_attrs[] = { &dev_attr_status.attr, NULL };
ATTRIBUTE_GROUPS(mfg);

static int chopin_mfg_setup(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *node;
	struct resource infra, spm, *res;
	struct chopin_mfg *m;
	struct clk_init_data init = {
		.name = "chopin-mfg-dvfs",
		.ops = &chopin_mfg_ops,
		.flags = CLK_GET_RATE_NOCACHE,
	};
	void __iomem *base, *power;
	int ret;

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
	ret = of_address_to_resource(node, 0, &infra);
	if (!ret)
		ret = of_address_to_resource(node, 1, &spm);
	of_node_put(node);
	if (ret || infra.start != 0x10001000 || resource_size(&infra) != 0x1000 ||
	    spm.start != 0x10006000 || resource_size(&spm) != 0x1000)
		return -EINVAL;
	power = devm_ioremap(dev, spm.start, resource_size(&spm));
	if (!power)
		return -ENOMEM;

	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->dev = dev;
	m->power = power;
	m->base = base;
	m->infra = devm_ioremap(dev, infra.start, resource_size(&infra));
	m->topckgen = devm_ioremap(dev, TOPCKGEN_BASE, TOPCKGEN_SIZE);
	m->apmixed = devm_ioremap(dev, APMIXED_BASE, APMIXED_SIZE);
	m->fhctl = devm_ioremap(dev, FHCTL_BASE, FHCTL_SIZE);
	if (!m->apmixed || !m->fhctl || !m->topckgen || !m->infra)
		return -ENOMEM;

	m->sram = devm_regulator_get_optional(dev, "sram");
	if (IS_ERR(m->sram))
		return dev_err_probe(dev, PTR_ERR(m->sram), "SRAM rail\n");
	m->gpu = devm_regulator_get_optional(dev, "core");
	if (IS_ERR(m->gpu))
		return dev_err_probe(dev, PTR_ERR(m->gpu), "MFG rail\n");

	dev_set_drvdata(dev, m);
	m->cur_khz = mfg_opps[0].freq_khz;
	m->hw.init = &init;
	ret = devm_clk_hw_register(dev, &m->hw);
	if (ret)
		return ret;
	ret = devm_of_clk_add_hw_provider(dev, of_clk_hw_simple_get, &m->hw);
	if (ret)
		return ret;
	guard(mutex)(&mfg_lock);
	mfg_provider = m;
	return 0;
}

static void chopin_mfg_remove(struct platform_device *pdev)
{
	struct chopin_mfg *m = platform_get_drvdata(pdev);

	guard(mutex)(&mfg_lock);
	mfg_provider = NULL;
	if (m->powered && mfg_stop(m))
		dev_err(m->dev, "MFG power-off failed during remove\n");
	WRITE_ONCE(live_khz, 0);
	WRITE_ONCE(live_uv, 0);
}

static const struct of_device_id mfg_ids[] = {
	{ .compatible = "xiaomi,chopin-mfg" },
	{}
};
MODULE_DEVICE_TABLE(of, mfg_ids);

static struct platform_driver mfg_driver = {
	.probe = chopin_mfg_setup,
	.remove = chopin_mfg_remove,
	.driver = {
		.name = "chopin-mfg",
		.of_match_table = mfg_ids,
		.dev_groups = mfg_groups,
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(mfg_driver);
MODULE_DESCRIPTION("Chopin MT6893 MFG FHCTL DVFS + VGPU voltage scaling provider (350..836 MHz)");
MODULE_LICENSE("GPL");
