// SPDX-License-Identifier: GPL-2.0-only
/* Preserve only the scanout buffer identified by chopin LK's overlay log. */
#include <linux/init.h>
#include <linux/memblock.h>
#include <linux/of_fdt.h>
#include <linux/platform_device.h>
#include <linux/platform_data/simplefb.h>
#include <linux/string.h>

#define LK_FB_RESERVE	0x78d20000ULL
#define LK_FB_BYTES	0x027e0000ULL
#define LK_PRIMARY	0x7a10c000ULL
#define LK_PITCH	4352U
#define LK_HEIGHT	2400U
#define LK_SIZE		(LK_PITCH * LK_HEIGHT)

static bool __initdata scanout_ready;
static bool swapchain;

void __init chopin_reserve_scanout(unsigned long node, phys_addr_t base, phys_addr_t size);

void __init chopin_reserve_scanout(unsigned long node, phys_addr_t base, phys_addr_t size)
{
	unsigned long root = of_get_flat_dt_root();
	const char *model;
	int len;

	if (scanout_ready || base != LK_FB_RESERVE || size != LK_FB_BYTES ||
	    !of_flat_dt_is_compatible(node, "mediatek,framebuffer") ||
	    !of_flat_dt_is_compatible(root, "mediatek,MT6893") ||
	    !of_get_flat_dt_prop(root, "xiaomi,chopin-bootfb", NULL))
		return;
	model = of_get_flat_dt_prop(root, "model", &len);
	if (!model || len != sizeof("MT6891Z/CZA") ||
	    memcmp(model, "MT6891Z/CZA", len))
		return;
	BUILD_BUG_ON(LK_PRIMARY < LK_FB_RESERVE);
	BUILD_BUG_ON(LK_PRIMARY + LK_SIZE > LK_FB_RESERVE + LK_FB_BYTES);
	BUILD_BUG_ON(LK_PRIMARY != LK_FB_RESERVE + 2 * LK_SIZE);
	BUILD_BUG_ON(4 * LK_SIZE > LK_FB_BYTES);
	/* LK marks this region as reserved RAM. Avoid a cached alias for WC. */
	swapchain = of_get_flat_dt_prop(root, "xiaomi,chopin-swapchain", NULL) != NULL;
	if (!memblock_mark_nomap(swapchain ? LK_FB_RESERVE : LK_PRIMARY,
				 swapchain ? 4 * LK_SIZE : LK_SIZE))
		scanout_ready = true;
}

static int __init chopin_bootfb_init(void)
{
	const struct simplefb_platform_data data = {
		.width = 1080,
		.height = LK_HEIGHT,
		.stride = LK_PITCH,
		.format = "a8r8g8b8",
	};
	struct resource region = DEFINE_RES_MEM(LK_PRIMARY, LK_SIZE);
	struct platform_device *pdev;

	if (!scanout_ready)
		return 0;
	pdev = platform_device_register_resndata(NULL, "simple-framebuffer",
			PLATFORM_DEVID_AUTO, &region, 1, &data, sizeof(data));
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	pr_info("chopin: registered LK display 1080x2400 stride=4352\n");
	return 0;
}
arch_initcall(chopin_bootfb_init);

/* Inspect the LK display only after checking MT6893 power and bus
 * isolation. Preserve the active video stream without touching DSI_EN.
 */
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <crypto/sha2.h>
#include <linux/hex.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kobject.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/sysfs.h>
#include <linux/sizes.h>
#include <linux/workqueue.h>

static bool chopin_disp_on(void __iomem *spm)
{
	return (readl(spm + 0x16c) & readl(spm + 0x170) & BIT(20)) &&
	       (readl(spm + 0x350) & 0x111f) == 0xd;
}

/* MT6885 display hand-off has separate bus request and acknowledge bits.
 * clk-mt6885-pg.c checks the ACK while asserting protection, not after
 * release. Never touch MMSYS with a live request or a fully isolated MM bus.
 */
#define CHOPIN_DISP_MM_MASK 0x0f33d7c3
static bool chopin_disp_isolated(void __iomem *infra)
{
	return (readl(infra + 0x220) & BIT(6)) ||
	       (readl(infra + 0x2d0) & CHOPIN_DISP_MM_MASK) ||
	       (readl(infra + 0xbb4) & BIT(21)) ||
	       (readl(infra + 0x2ec) & CHOPIN_DISP_MM_MASK) == CHOPIN_DISP_MM_MASK;
}

static unsigned int chopin_output(void __iomem *pio, int pin)
{
	return !!(readl(pio + 0x100 + 0x10 * (pin / 32)) & BIT(pin % 32));
}

struct chopin_path {
	u32 enabled, source, pitch, changes, wraps, previous;
	u32 last_in, in_changes, raw_changes, invalid, zeros, ends;
	u32 lo, hi, rdma_error, ovl_error;
	u32 smi_busy, smi_greq, layer_valid, layer_ready, flow, layer_fault;
};

/*
 * Direct-link defaults in Xiaomi MT6893 mtk_disp_ovl.c,
 * mtk_ovl_cal_golden_setting() and mtk_ovl_golden_setting().
 * Only layer 0 is active on these two 2L engines. Preserve all other
 * layers, the enable bit, addresses, timing, clocks and IRQ state.
 */
static const struct chopin_field {
	u16 offset;
	u32 mask;
	u32 value;
} ovl_dl[] = {
	{ 0x0c8, 0x03ff03ff, 0x03ff03ff }, /* pre-ultra and ultra thresholds */
	{ 0x0d0, 0x0fff03ff, 384U << 16 }, /* FIFO entries and threshold */
	{ 0x1e0, 0x7fff0fff, 0x207f00ff }, /* normal and urgent requests */
	{ 0x1f8, 0xffff000f, 0xf1ff0007 }, /* layer 0 and common request policy */
	{ 0x1fc, 0x33ff000f, 0x00000007 }, /* layer 0 urgent requests */
	{ 0x20c, 0x0000ffff, 0x00008040 }, /* direct-link source select */
	{ 0x210, 0x00ffffff, 0 },
	{ 0x220, 0x80fff000, BIT(31) },
	{ 0x00c, BIT(18) | BIT(19), 0 },
};

static u32 chopin_ovl_diff(void __iomem *ovl)
{
	u32 bits = 0;
	int k;

	for (k = 0; k < ARRAY_SIZE(ovl_dl); k++) {
		const struct chopin_field *f = &ovl_dl[k];

		if ((readl(ovl + f->offset) & f->mask) != f->value)
			bits |= BIT(k);
	}
	return bits;
}

/* MT6893 mtk_rdma_cal_golden_setting() for one 540x2400 path,
 * 60 Hz, 8 bpc video, 16-byte FIFO units and a 35 KiB FIFO.
 * Preserve FIFO underflow reporting. No SRAM routing or clock changes.
 */
#define CHOPIN_RATE (540ULL * 2400 * 60 * 3 / 1000 * 125 / 16000)
#define CHOPIN_TH(x) ((u32)DIV_ROUND_UP(CHOPIN_RATE * (x), 1000))
#define CHOPIN_PAIR(lo, hi) (CHOPIN_TH(lo) | (CHOPIN_TH(hi) << 16))
static const struct chopin_field rdma_dl[] = {
	{ 0x040, 0x3fff3fff, 2240U << 16 },
	{ 0x030, 0xffff3fff, BIT(31) | CHOPIN_PAIR(245, 255) },
	{ 0x034, 0xffff3fff, BIT(31) | CHOPIN_PAIR(230, 245) },
	{ 0x03c, 0x00003fff, 256 },
	{ 0x0e8, 0xffff3fff, CHOPIN_PAIR(113, 117) },
};

static u32 chopin_rdma_diff(void __iomem *rdma)
{
	u32 bits = 0;
	int k;

	for (k = 0; k < ARRAY_SIZE(rdma_dl); k++) {
		const struct chopin_field *f = &rdma_dl[k];

		if ((readl(rdma + f->offset) & f->mask) != f->value)
			bits |= BIT(k);
	}
	return bits;
}

/*
 * mt6893.dts connects the left/right 2L overlays to LARB1/0 port 6.
 * Keep the uncompressed pixel ports independent of the HDR ports.
 * Only compare the flow bits of RDMA0_DBG, never emit the pixel field.
 */
static void chopin_bus_sample(void __iomem *ovl, struct chopin_path *p)
{
	u32 flags = readl(ovl + 0x24c);

	p->smi_busy += !!(flags & BIT(30));
	p->smi_greq += !!(flags & BIT(31));
	p->layer_valid += !!(flags & BIT(29));
	p->layer_ready += !!(flags & BIT(28));
	p->flow |= readl(ovl + 0x240) & GENMASK(9, 0);
	p->layer_fault |= readl(ovl + 8) & (BIT(2) | BIT(5) | BIT(9) | BIT(13));
}

/* MT6885 smi_conf.h and mt6885_mtk_sodi_config(). Only make changes at
 * boot. Do not lower existing limits or touch IOMMU, clocks or SODI.
 */
static void chopin_bus_handoff(void __iomem **regs, struct chopin_path *p,
			       bool initial, u32 mode)
{
	void __iomem *emi = regs[3] + 0xf8;
	const u32 sel = BIT(0) | BIT(2), halt = BIT(18) | BIT(19);
	u32 mask = sel | halt, saved = readl(emi) & mask;
	u32 w[2], n[2];
	bool good = true;
	int i;

	if (!mode || mode > 2 || (readl(regs[3] + 0x110) &
	    (BIT(19) | BIT(23) | BIT(27) | BIT(31))))
		return;
	for (i = 0; i < 2; i++) {
		void __iomem *larb = regs[12 - i];

		w[i] = readl(larb + 0x118);
		n[i] = readl(larb + 0x218);
		if (initial)
			pr_info("chopin arbitration pipe=%d priority=%x throttle=%x burst=%u smi_id=%u\n",
				i, readl(larb + 0x20), readl(larb + 0x24),
				(readl(regs[9 + i] + 0x1f4) >> 28) & 1,
				readl(regs[9 + i] + 0x24) & 1);
		if (w[i] || n[i] != 0x3f3f || saved != halt ||
		    p[i].lo >= 2400 || p[i].hi < 2300 || p[i].rdma_error ||
		    p[i].ovl_error || p[i].invalid)
			good = false;
		pr_info_ratelimited("chopin fetch pipe=%d weight=%u limit=%u busy=%u req=%u valid=%u ready=%u fsm=%x fault=%x\n",
				    i, w[i], n[i], p[i].smi_busy, p[i].smi_greq,
				    p[i].layer_valid, p[i].layer_ready, p[i].flow,
				    p[i].layer_fault);
	}
	pr_info_ratelimited("chopin bus initial=%u mode=%u emi=%x sodi=%x dsi_fault=%x\n",
			    initial, mode, saved, readl(regs[3] + 0xf4) & 0xff00,
			    (u32)(readl(regs[4] + 0xc) & (BIT(12) | BIT(14))));
	if (!initial || !good || mode == 1 ||
	    of_property_read_bool(of_root, "xiaomi,chopin-rdma-qos"))
		return;
	/* Port 6 WRR only. Preserve both 6-bit limits in OSTD as handed off.
	 * Refuse the write unless both sides match the observed LK state.
	 */
	for (i = 0; i < 2; i++)
		writel(7, regs[12 - i] + 0x118);
	for (i = 0; i < 2; i++)
		if (readl(regs[12 - i] + 0x118) != 7 ||
		    readl(regs[12 - i] + 0x218) != n[i])
			good = false;
	if (!good)
		for (i = 0; i < 2; i++)
			writel(w[i], regs[12 - i] + 0x118);
	pr_info("chopin bus readback mode=%u ok=%u\n", mode, good);
}

static void chopin_ovl_handoff(void __iomem **regs, bool initial,
			       struct chopin_path *p, u32 mode)
{
	u32 saved[2][ARRAY_SIZE(rdma_dl)];
	bool apply = initial && of_property_read_bool(of_root, "xiaomi,chopin-rdma-qos");
	int j, k;

	for (j = 0; j < 2; j++) {
		void __iomem *ovl = regs[9 + j];
		void __iomem *rdma = regs[6 + 2 * j];

		if (initial)
			pr_info("chopin 2l pipe=%d src=%x fifo=%x gmc=%x req=%x rdma=%x\n",
				j, readl(ovl + 0x2c) & 3, readl(ovl + 0xd0),
				readl(ovl + 0xc8), readl(ovl + 0x1e0), readl(rdma + 0x40));
		if (!(readl(ovl + 0xc) & 1) || (readl(ovl + 0x2c) & 3) != 1 ||
		    (readl(rdma + 0x10) & 3) != 1 ||
		    readl(ovl + 0xf40) != LK_PRIMARY + 540 * 4 * j ||
		    readl(ovl + 0x38) != (LK_HEIGHT << 16 | 540) ||
		    (readl(ovl + 0x44) & 0xffff) != LK_PITCH)
			return;
	}
	if (mode && !chopin_ovl_diff(regs[9]) && !chopin_ovl_diff(regs[10]))
		chopin_bus_handoff(regs, p, initial, mode);
	pr_info_ratelimited("chopin ovl initial=%u apply=0 diff=%x/%x\n",
			    initial, chopin_ovl_diff(regs[9]), chopin_ovl_diff(regs[10]));
	pr_info_ratelimited("chopin rdma initial=%u apply=%u diff=%x/%x\n",
			    initial, apply, chopin_rdma_diff(regs[6]), chopin_rdma_diff(regs[8]));
	if (initial) {
		for (j = 0; j < 2; j++) {
			void __iomem *rdma = regs[6 + 2 * j];

			pr_info("chopin gmc pipe=%d size=%u,%u pre=%x ultra=%x req=%x urgent=%x\n",
				j, readl(rdma + 0x14) & 0x1fff, readl(rdma + 0x18) & 0xfffff,
				readl(rdma + 0x30), readl(rdma + 0x34), readl(rdma + 0x3c),
				readl(rdma + 0xe8));
		}
	}
	if (!apply || chopin_ovl_diff(regs[9]) || chopin_ovl_diff(regs[10]) ||
	    readl(regs[6] + 0x40) != 0x88c00000 || readl(regs[8] + 0x40) != 0x80c00020)
		return;
	for (j = 0; j < 2; j++) {
		void __iomem *rdma = regs[6 + 2 * j];

		if ((readl(rdma + 0x14) & 0x1fff) != 540 ||
		    (readl(rdma + 0x18) & 0xfffff) != LK_HEIGHT)
			return;
	}
	/* Only at initial handoff, not on sysfs reads. */
	for (k = 0; k < ARRAY_SIZE(rdma_dl); k++) {
		const struct chopin_field *f = &rdma_dl[k];

		for (j = 0; j < 2; j++) {
			void __iomem *addr = regs[6 + 2 * j] + f->offset;
			u32 old = readl(addr);

			saved[j][k] = old & f->mask;
			if (saved[j][k] != f->value)
				writel((old & ~f->mask) | f->value, addr);
		}
	}
	msleep(35);
	if (chopin_rdma_diff(regs[6]) || chopin_rdma_diff(regs[8])) {
		for (k = ARRAY_SIZE(rdma_dl) - 1; k >= 0; k--) {
			const struct chopin_field *f = &rdma_dl[k];

			for (j = 0; j < 2; j++) {
				void __iomem *addr = regs[6 + 2 * j] + f->offset;

				writel((readl(addr) & ~f->mask) | saved[j][k], addr);
			}
		}
		pr_err("chopin rdma QoS readback mismatch, reverted\n");
	} else {
		pr_info("chopin rdma QoS verified\n");
	}
}

static void chopin_layer(void __iomem *ovl, int layers, unsigned int pipe,
			 struct chopin_path *p)
{
	u32 sources = readl(ovl + 0x2c);
	int i;

	if (!(readl(ovl + 0xc) & 1))
		return;
	p->enabled |= 1;
	for (i = 0; i < layers; i++) {
		u32 addr, size, pitch;

		if (!(sources & BIT(i)))
			continue;
		p->enabled |= 2;
		addr = readl(ovl + 0xf40 + i * 0x20);
		size = readl(ovl + 0x38 + i * 0x20);
		pitch = readl(ovl + 0x44 + i * 0x20) & 0xffff;
		if (size != (LK_HEIGHT << 16 | 540) || pitch != LK_PITCH)
			continue;
		p->pitch = pitch;
		if (addr == LK_PRIMARY + pipe * 540 * 4)
			p->source = 1;
		else if (swapchain && !p->source && !i && layers == 2 &&
			 (addr == LK_FB_RESERVE + pipe * 2160 ||
			  addr == LK_FB_RESERVE + LK_SIZE + pipe * 2160 ||
			  addr == LK_PRIMARY + LK_SIZE + pipe * 2160))
			p->source = addr < LK_PRIMARY ?
				4 + (addr - LK_FB_RESERVE) / LK_SIZE : 6;
		else if (!p->source && addr == LK_FB_RESERVE + pipe * 540 * 4)
			p->source = 2;
		else if (!p->source && addr == LK_PRIMARY)
			p->source = 3;
	}
}

static DEFINE_MUTEX(chopin_scan_lock);
static u32 chopin_lk_start;
#define CHOPIN_DSI_START BIT(0)
#define CHOPIN_VM_CMD_START BIT(16)

/*
 * One attempt on the exact dual-pipe failure observed in round 82. The
 * MT6885 video stop path switches to CMD mode, clears START and waits for
 * BUSY to drop. Resume the same sync-pulse video mode, including on
 * timeout. Leave command RAM, IRQ latches, PHY, PLL and panel untouched.
 * No sysfs read can trigger the sequence.
 */
static void chopin_try_video(void __iomem **regs, struct chopin_path *p)
{
	void __iomem *dsi = regs[4];
	u32 status, mode = readl(dsi + 0x14);
	u32 start, ctrl, irq;
	int j, rc;

	for (j = 0; j < 2; j++) {
		if (p[j].enabled != 7 || p[j].source != 1 || p[j].pitch != LK_PITCH ||
		    p[j].invalid || p[j].hi > 64 || p[j].layer_valid < 90 ||
		    p[j].layer_ready > 5 || p[j].rdma_error != 1 ||
		    p[j].layer_fault != 0x24 || chopin_ovl_diff(regs[9 + j])) {
			pr_info("chopin video skip pipe=%d enabled=%x source=%u pitch=%u\n",
				j, p[j].enabled, p[j].source, p[j].pitch);
			return;
		}
	}
	start = readl(dsi);
	ctrl = readl(dsi + 0x10);
	irq = readl(dsi + 0xc);
	/* Xiaomi mtk_dsi_vm_start() sets VM_CMD_START on a rising edge.
	 * LK can leave that strobe high while streaming. Compare with the
	 * working handoff; do not replay it when restarting the video.
	 */
	pr_info("chopin video state handoff=%x start=%x cmd_done=%u\n",
		chopin_lk_start, start, !!(irq & BIT(5)));
	if ((mode & (BIT(20) | BIT(17) | BIT(16) | 3)) != 1 ||
	    start != chopin_lk_start ||
	    (start != CHOPIN_DSI_START &&
	     start != (CHOPIN_DSI_START | CHOPIN_VM_CMD_START)) ||
	    (ctrl & (BIT(4) | BIT(2) | BIT(0))) ||
	    (irq & 0x80005000) != 0x80005000) {
		pr_info("chopin video skip mode=%x start=%x ctrl=%x irq=%x\n",
			mode, start, ctrl, irq & 0x80005000);
		return;
	}
	if (!chopin_disp_on(regs[0]) || chopin_disp_isolated(regs[1])) {
		pr_info("chopin video skip power\n");
		return;
	}
	/* Wait for the end of a video data period. */
	if (readl_poll_timeout(dsi + 0x164, status, (status & 0xff) == 0x40, 10, 25000)) {
		pr_info("chopin video skip porch\n");
		return;
	}
	if (readl(dsi) != start || readl(dsi + 0x14) != mode) {
		pr_info("chopin video skip changed\n");
		return;
	}
	writel(mode & ~3U, dsi + 0x14);
	writel(0, dsi);
	rc = readl_poll_timeout(dsi + 0xc, status, !(status & BIT(31)), 20, 35000);
	writel(mode, dsi + 0x14);
	if (readl(dsi + 0x14) != mode) {
		pr_err("chopin video mode restore failed\n");
		return;
	}
	writel(CHOPIN_DSI_START, dsi);
	msleep(45);
	pr_info("chopin video resumed start=%x\n", readl(dsi));
	pr_info("chopin video retry idle=%u active=%u\n", !rc,
		!!(readl(dsi + 0xc) & BIT(31)));
}

/* MT6885 MMSYS DL_VALID/READY pairs, ordered from RDMA to DSI.
 * These are snapshots, not hardware transfer counters. Field values can
 * change between MMIO reads. Never sample the image or command payload.
 */
static const struct {
	u16 valid, ready;
	u32 bits;
} chopin_links[] = {
	{ 0xe9c, 0xea8, BIT(2) | BIT(4) | BIT(12) | BIT(14) | BIT(15) |
			BIT(19) | BIT(20) | BIT(23) | BIT(25) | BIT(27) | BIT(30) | BIT(31) },
	{ 0xea0, 0xeac, BIT(0) | BIT(13) },
	{ 0xea4, 0xeb0, BIT(21) | BIT(22) | BIT(23) | BIT(24) | BIT(25) | BIT(26) | BIT(27) },
	{ 0xe80, 0xe70, BIT(0) | BIT(3) | BIT(8) | BIT(17) | BIT(22) },
	{ 0xe84, 0xe74, BIT(28) },
	{ 0xe88, 0xe78, BIT(13) },
};

struct chopin_link_stats {
	u8 valid, ready, both;
};

static void chopin_sample_links(void __iomem *mm, struct chopin_link_stats *stats)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(chopin_links); i++) {
		u32 v = readl(mm + chopin_links[i].valid);
		u32 r = readl(mm + chopin_links[i].ready);
		u32 mask = chopin_links[i].bits;

		while (mask) {
			u32 b = mask & -mask;
			struct chopin_link_stats *s = &stats[i * 32 + __ffs(b)];

			s->valid += !!(v & b);
			s->ready += !!(r & b);
			s->both += !!(v & r & b);
			mask &= mask - 1;
		}
	}
}

static int chopin_link_report(char *buf, int off, void __iomem **regs,
			      struct chopin_link_stats *stats)
{
	void __iomem *dsc = regs[13], *mutex = regs[14];
	int i;

	off += sysfs_emit_at(buf, off, "link dsc=%x irq=%x wh=%x/%x slice=%x/%x chunk=%x mode=%x shadow=%x ",
			     readl(dsc), readl(dsc + 8) & 15, readl(dsc + 0x18),
			     readl(dsc + 0x1c), readl(dsc + 0x20), readl(dsc + 0x24),
			     readl(dsc + 0x28), readl(dsc + 0x30), readl(dsc + 0x200));
	off += sysfs_emit_at(buf, off, "mutex=%x/%x/%x/%x", readl(mutex + 0x20),
			     readl(mutex + 0x2c), readl(mutex + 0x30), readl(mutex + 0x34));
	for (i = 0; i < ARRAY_SIZE(chopin_links) * 32; i++) {
		struct chopin_link_stats *s = &stats[i];

		if (chopin_links[i / 32].bits & BIT(i % 32))
			off += sysfs_emit_at(buf, off, " %d=%u,%u,%u", i, s->valid,
					     s->ready, s->both);
	}
	return off + sysfs_emit_at(buf, off, "\n");
}

static u32 chopin_mask_original[2];
static bool chopin_mask_applied;
static bool chopin_corners_owned;
static dma_addr_t chopin_corner_dma;
static const char *chopin_corner_step = "unseen";
static u32 chopin_corner_windows;

static bool chopin_corner_window(void __iomem **regs)
{
	u32 left, right;

	chopin_corner_windows++;
	if (!chopin_disp_on(regs[0]) || chopin_disp_isolated(regs[1]) ||
	    (readl(regs[3] + 0x100) & (BIT(26) | BIT(27))) ||
	    (readl(regs[3] + 0x110) & (BIT(8) | BIT(9))))
		return false;
	left = readl(regs[6] + 0x12c);
	right = readl(regs[8] + 0x12c);
	return left > 500 && left < 1700 && right > 500 && right < 1700 &&
	       abs((int)left - (int)right) < 64;
}

/* K10A left and right masks are independent of the pixel buffer. LK's
 * mask pointers are outside its framebuffer reservation. Switch only the
 * two read addresses, to coherent pages retained for the life of scanout.
 * Neither a user-provided address nor the old memory is dereferenced.
 */
static void chopin_own_corners(void __iomem **regs)
{
	static const char * const names[] = {
		"xiaomi,chopin-corner-left", "xiaomi,chopin-corner-right",
	};
	static const char * const hashes[] = {
		"745c4356e3fcf92b8a8432fd3762411d0e0e7f4392d81136197a6579a8b84860",
		"c20961a0de253cac25213a92419e6382e89256d0dca33f783d47d09c2021698f",
	};
	static const u32 length[] = { 2099, 3388 };
	const u8 *pattern[2];
	u8 digest[SHA256_DIGEST_SIZE], want[SHA256_DIGEST_SIZE];
	struct platform_device *owner;
	u32 old[2];
	bool inside;
	u8 *area;
	int j, n;

	chopin_corner_step = "controller";
	if (PAGE_SIZE != 4096 || readl(regs[13]) != 0x10009 ||
	    (readl(regs[13] + 8) & 14) || (readl(regs[3] + 0x110) &
	    (BIT(19) | BIT(23) | BIT(27) | BIT(31))))
		return;
	for (j = 0; j < 2; j++) {
		/* POSTMASK0/1 are on port zero of LARB0/1 respectively. */
		chopin_corner_step = "port";
		if (chopin_mask_original[j] != 0x146 ||
		    readl(regs[15 + j] + 0x104) != length[j] ||
		    (readl(regs[11 + j] + 0x380) & 0xff01))
			return;
		old[j] = readl(regs[15 + j] + 0x100);
		chopin_corner_step = "payload";
		pattern[j] = of_get_property(of_root, names[j], &n);
		if (!pattern[j] || n != length[j] || hex2bin(want, hashes[j], sizeof(want)))
			return;
		chopin_corner_step = "hash";
		sha256(pattern[j], n, digest);
		if (memcmp(want, digest, sizeof(want)))
			return;
	}
	chopin_corner_step = "device";
	owner = platform_device_register_simple("chopin-corners", PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(owner))
		return;
	chopin_corner_step = "dma_mask";
	if (dma_coerce_mask_and_coherent(&owner->dev, DMA_BIT_MASK(32)))
		goto unregister;
	chopin_corner_step = "allocation";
	area = dma_alloc_coherent(&owner->dev, 2 * PAGE_SIZE, &chopin_corner_dma, GFP_KERNEL);
	if (!area)
		goto unregister;
	chopin_corner_step = "address";
	if (!IS_ALIGNED(chopin_corner_dma, PAGE_SIZE) ||
	    chopin_corner_dma < 0x40000000 || chopin_corner_dma > 0xffffe000)
		goto free;
	for (j = 0; j < 2; j++)
		memcpy(area + j * PAGE_SIZE, pattern[j], length[j]);
	dma_wmb();
	/* Both pipes must be well clear of the 139-line top/bottom masks. */
	chopin_corner_step = "window";
	if (read_poll_timeout(chopin_corner_window, inside, inside, 50, 50000, false, regs))
		goto free;
	chopin_corner_step = "changed";
	for (j = 0; j < 2; j++)
		if (readl(regs[15 + j] + 0x100) != old[j] ||
		    readl(regs[15 + j] + 0x20) != chopin_mask_original[j])
			goto free;
	for (j = 0; j < 2; j++)
		writel(lower_32_bits(chopin_corner_dma + j * PAGE_SIZE), regs[15 + j] + 0x100);
	/* After either address write, hardware may cache a pointer. Retain
	 * the pages even if readback fails and the old pointers are restored.
	 */
	chopin_corner_step = "readback";
	msleep(40);
	for (j = 0; j < 2; j++) {
		if (readl(regs[15 + j] + 0x100) != chopin_corner_dma + j * PAGE_SIZE) {
			writel(old[0], regs[15] + 0x100);
			writel(old[1], regs[16] + 0x100);
			return;
		}
	}
	chopin_corner_step = "owned";
	chopin_corners_owned = true;
	return;
free:
	dma_free_coherent(&owner->dev, 2 * PAGE_SIZE, area, chopin_corner_dma);
unregister:
	platform_device_unregister(owner);
}

/* Optional alternative for a missing pair of Linux-owned corner masks.
 * Match the MT6885 driver's fallback by changing only POSTMASK_CFG.RELAY.
 * Never read pattern data, supply a new DMA pointer or change the routing.
 */
static void chopin_mask_init(void __iomem **regs, struct chopin_path *p)
{
	int j;

	for (j = 0; j < 2; j++) {
		void __iomem *m = regs[15 + j];
		u32 cfg = readl(m + 0x20);

		chopin_corner_step = j ? "right" : "left";
		chopin_mask_original[j] = cfg;
		if (!(readl(m) & 1) || (cfg & 3) != 2 ||
		    readl(m + 0x30) != (540U << 16 | LK_HEIGHT) ||
		    p[j].source != 1 || p[j].enabled != 7 || p[j].pitch != LK_PITCH ||
		    p[j].rdma_error || p[j].ovl_error || p[j].invalid || p[j].hi < 2300)
			return;
	}
	if (of_property_read_bool(of_root, "xiaomi,chopin-corner-left") &&
	    !of_property_read_bool(of_root, "xiaomi,chopin-mask-relay")) {
		chopin_own_corners(regs);
		return;
	}
	if (!of_property_read_bool(of_root, "xiaomi,chopin-mask-relay") ||
	    chopin_mask_original[0] != chopin_mask_original[1] ||
	    readl(regs[13]) != 0x10009 || (readl(regs[13] + 8) & 14) ||
	    !chopin_disp_on(regs[0]) || chopin_disp_isolated(regs[1]))
		return;
	for (j = 0; j < 2; j++)
		writel(chopin_mask_original[j] | 1, regs[15 + j] + 0x20);
	msleep(35);
	for (j = 0; j < 2; j++) {
		if (readl(regs[15 + j] + 0x20) != (chopin_mask_original[j] | 1)) {
			writel(chopin_mask_original[0], regs[15] + 0x20);
			writel(chopin_mask_original[1], regs[16] + 0x20);
			return;
		}
	}
	chopin_mask_applied = true;
}

static int chopin_mask_report(char *buf, int off, void __iomem **regs)
{
	int j;

	off += sysfs_emit_at(buf, off, "mask applied=%u", chopin_mask_applied);
	for (j = 0; j < 2; j++) {
		void __iomem *m = regs[15 + j];
		u32 addr = readl(m + 0x100), len = readl(m + 0x104);
		u32 in_fb = addr >= LK_FB_RESERVE && len &&
			    (u64)addr + len <= LK_FB_RESERVE + LK_FB_BYTES;

		off += sysfs_emit_at(buf, off, " pipe%d=%x,%x,%x,%x,%x,%u,%u", j,
				     chopin_mask_original[j], readl(m), readl(m + 0x20),
				     readl(m + 0x30), readl(m + 0xc) & 0x1f17, len, in_fb);
	}
	if (of_property_read_bool(of_root, "xiaomi,chopin-corner-left"))
		off += sysfs_emit_at(buf, off, "\ncorner-step=%s windows=%u\ncorners owned=%u verified=%u",
				     chopin_corner_step, chopin_corner_windows,
				     chopin_corners_owned, chopin_corners_owned &&
				     readl(regs[15] + 0x100) == chopin_corner_dma &&
				     readl(regs[16] + 0x100) == chopin_corner_dma + PAGE_SIZE);
	return off + sysfs_emit_at(buf, off, "\n");
}

static ssize_t chopin_measure(char *buf, bool initial)
{
	static const phys_addr_t base[] = {
		0x10006000, 0x10001000, 0x10005000, 0x14116000, 0x1400e000,
		0x14000000, 0x14003000, 0x14100000, 0x14103000,
		0x14001000, 0x14101000,
		0x14118000, 0x14119000,
		0x14124000, 0x14117000,
		0x1400d000, 0x1410d000,
	};
	void __iomem *regs[ARRAY_SIZE(base)] = {};
	struct chopin_link_stats stats[ARRAY_SIZE(chopin_links) * 32] = {};
	bool links;
	struct chopin_path p[2] = {};
	u32 power = 0, isolated = 1, gates = 0, dsi = 0, mode = 0, height = 0;
	u32 cg0, cg1, cg2, pins, done = 0, bus = 0;
	u32 start = 0, busy = 0, hs = 0, wc = 0, video = 0, states = 0;
	ssize_t ret = -ENOMEM;
	int i, j;

	of_property_read_u32(of_root, "xiaomi,chopin-display-bus", &bus);
	links = bus && of_property_read_bool(of_root, "xiaomi,chopin-links");
	for (i = 0; i < ARRAY_SIZE(base) - (links ? 0 : bus ? 4 : 6); i++) {
		regs[i] = ioremap(base[i], SZ_4K);
		if (!regs[i])
			goto out;
	}
	pins = chopin_output(regs[2], 42) | (chopin_output(regs[2], 126) << 1) |
	       (chopin_output(regs[2], 148) << 2);
	pr_info_ratelimited("chopin eint19 input=%u output=%u mux=%u\n",
			    (readl(regs[2] + 0x200) >> 19) & 1,
			    (readl(regs[2]) >> 19) & 1,
			    (readl(regs[2] + 0x320) >> 12) & 0xf);
	power = chopin_disp_on(regs[0]);
	isolated = chopin_disp_isolated(regs[1]);
	pr_info_ratelimited("chopin disp request=%lx/%x/%lx ack=%lx/%x/%lx\n",
			    readl(regs[1] + 0x220) & BIT(6),
			    readl(regs[1] + 0x2d0) & CHOPIN_DISP_MM_MASK,
			    readl(regs[1] + 0xbb4) & BIT(21),
			    readl(regs[1] + 0x228) & BIT(6),
			    readl(regs[1] + 0x2ec) & CHOPIN_DISP_MM_MASK,
			    readl(regs[1] + 0xbc4) & BIT(21));
	if (!power || isolated || !chopin_disp_on(regs[0]))
		goto report;
	cg0 = readl(regs[3] + 0x100);
	cg1 = readl(regs[3] + 0x110);
	cg2 = readl(regs[3] + 0x1a0);
	links = links && !(cg0 & BIT(19)) && !(cg1 & BIT(12));
	if (!(cg0 & BIT(30))) {
		gates |= BIT(2);
		dsi = !!(readl(regs[4] + 0x10) & BIT(1));
		mode = readl(regs[4] + 0x14) & 3;
		height = readl(regs[4] + 0x2c) & 0x7fff;
		start = readl(regs[4]) & 1;
		busy = !!(readl(regs[4] + 0xc) & BIT(31));
		hs = readl(regs[4] + 0x104) & 1;
		wc = readl(regs[4] + 0x1c) & 0x7fff;
	}
	if (!(cg2 & BIT(0)))
		gates |= BIT(3);
	for (j = 0; j < 2; j++) {
		if ((cg0 & BIT(j ? 20 : 2)) || (cg1 & BIT(8 + j)))
			continue;
		gates |= BIT(j);
		p[j].enabled = (readl(regs[6 + j * 2] + 0x10) & 1) << 2;
		p[j].previous = readl(regs[6 + j * 2] + 0x12c);
		p[j].last_in = readl(regs[6 + j * 2] + 0x124);
		p[j].lo = U32_MAX;
		chopin_layer(regs[5 + j * 2], 4, j, &p[j]);
		if (!(cg0 & BIT(16 + j)))
			chopin_layer(regs[9 + j], 2, j, &p[j]);
	}
	for (i = 0; i < 100 && (gates & 3); i++) {
		usleep_range(450, 600);
		if (!chopin_disp_on(regs[0]) || chopin_disp_isolated(regs[1]) ||
		    cg0 != readl(regs[3] + 0x100) || cg1 != readl(regs[3] + 0x110))
			break;
		if (links)
			chopin_sample_links(regs[3], stats);
		for (j = 0; j < 2; j++) {
			u32 line, in, status;

			if (!(gates & BIT(j)))
				continue;
			line = readl(regs[6 + j * 2] + 0x12c);
			in = readl(regs[6 + j * 2] + 0x124);
			p[j].in_changes += in != p[j].last_in;
			p[j].last_in = in;
			p[j].raw_changes += line != p[j].previous;
			p[j].invalid += line > LK_HEIGHT;
			p[j].zeros += !line;
			p[j].ends += line == LK_HEIGHT;
			p[j].lo = min(p[j].lo, line);
			p[j].hi = max(p[j].hi, line);
			/* Read only. Status bits may be latched from an earlier
			 * frame. Do not acknowledge interrupts owned by firmware.
			 */
			status = readl(regs[6 + j * 2] + 4);
			p[j].rdma_error |= (status >> 3) & 3;
			status = readl(regs[5 + j * 2] + 8);
			if (!(cg0 & BIT(16 + j)))
				status |= readl(regs[9 + j] + 8);
			p[j].ovl_error |= (status >> 2) & 1;
			if (bus && !(cg0 & BIT(16 + j)))
				chopin_bus_sample(regs[9 + j], &p[j]);
			if (line <= LK_HEIGHT && p[j].previous <= LK_HEIGHT) {
				p[j].changes += line != p[j].previous;
				p[j].wraps += line < p[j].previous;
			}
			p[j].previous = line;
		}
		if (gates & BIT(2)) {
			u32 state = readl(regs[4] + 0x164) & 0xff;

			states |= state;
			video += state == BIT(5);
		}
		done++;
	}
	if (done == 100 && !(cg0 & (BIT(16) | BIT(17))) &&
	    gates == 15 && pins == 3 && start && busy && hs && wc == 1080 &&
	    height == LK_HEIGHT && mode == 1 && video && chopin_disp_on(regs[0]) &&
	    !chopin_disp_isolated(regs[1]) && (!initial ||
	    (p[0].changes > 10 && p[1].changes > 10 && p[0].wraps && p[1].wraps))) {
		chopin_ovl_handoff(regs, initial, p, bus);
		if (initial && links && bus == 1 && !(cg0 & (BIT(26) | BIT(27))))
			chopin_mask_init(regs, p);
		if (initial && bus == 1 && !p[0].invalid && !p[1].invalid &&
		    !p[0].rdma_error && !p[1].rdma_error &&
		    !p[0].ovl_error && !p[1].ovl_error &&
		    p[0].hi >= 2300 && p[1].hi >= 2300)
			chopin_lk_start = readl(regs[4]);
		if (!buf && !initial && bus == 1 &&
		    !of_property_read_bool(of_root, "xiaomi,chopin-rdma-qos"))
			chopin_try_video(regs, p);
	}
report:
	for (j = 0; j < 2 && done; j++) {
		if (!(gates & BIT(j)))
			continue;
		pr_info_ratelimited("chopin pipe=%d in=%u raw=%u bad=%u zero=%u end=%u range=%u-%u err=%u/%u\n",
				    j, p[j].in_changes, p[j].raw_changes, p[j].invalid,
				    p[j].zeros, p[j].ends, p[j].lo, p[j].hi,
				    p[j].rdma_error, p[j].ovl_error);
	}
	pr_info_ratelimited("chopin stream initial=%u start=%u busy=%u hs=%u wc=%u states=%x video=%u\n",
			    initial, start, busy, hs, wc, states, video);
	if (!buf) {
		ret = 0;
		goto out;
	}
	ret = sysfs_emit(buf, "power=%u isolated=%u pins=%u gates=%u dsi=%u mode=%u height=%u samples=%u left=%u,%u,%u,%u,%u right=%u,%u,%u,%u,%u\n",
			 power, isolated, pins, gates, dsi, mode, height, done,
			 p[0].enabled, p[0].source, p[0].pitch, p[0].changes, p[0].wraps,
			 p[1].enabled, p[1].source, p[1].pitch, p[1].changes, p[1].wraps);
	if (links && done == 100 && gates == 15 && chopin_disp_on(regs[0]) &&
	    !chopin_disp_isolated(regs[1]) && cg0 == readl(regs[3] + 0x100) &&
	    cg1 == readl(regs[3] + 0x110)) {
		ret = chopin_link_report(buf, ret, regs, stats);
		if (!(cg0 & (BIT(26) | BIT(27))))
			ret = chopin_mask_report(buf, ret, regs);
	}
out:
	for (i = 0; i < ARRAY_SIZE(base); i++)
		if (regs[i])
			iounmap(regs[i]);
	return ret;
}

static ssize_t scanout_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	guard(mutex)(&chopin_scan_lock);
	return chopin_measure(buf, false);
}

static void chopin_video_work(struct work_struct *work)
{
	guard(mutex)(&chopin_scan_lock);
	pr_info("chopin video check begin\n");
	chopin_measure(NULL, false);
	pr_info("chopin video check done\n");
}

static DECLARE_DELAYED_WORK(chopin_video_once, chopin_video_work);

static struct kobj_attribute chopin_scan = __ATTR(chopin_scanout, 0400, scanout_show, NULL);

static int __init chopin_scan_init(void)
{
	const char *args;

	if (!scanout_ready || !of_property_read_bool(of_root, "xiaomi,chopin-scanout-check"))
		return 0;
	if (of_property_read_bool(of_root, "xiaomi,chopin-scanout-check") &&
	    !of_property_read_string(of_chosen, "bootargs", &args) &&
	    strstr(args, "panel_name=dsi_k10a_42_02_0b_dsc_vdo") &&
	    strstr(args, "mtk_drm.panel_opt=0x53,0x42,")) {
		chopin_measure(NULL, true);
		if (of_property_read_bool(of_root, "xiaomi,chopin-video-once"))
			schedule_delayed_work(&chopin_video_once, 60 * HZ);
	}
	return sysfs_create_file(firmware_kobj, &chopin_scan.attr);
}
late_initcall(chopin_scan_init);
