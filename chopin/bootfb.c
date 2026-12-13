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
	/* LK marks this region as reserved RAM. Avoid a cached alias for WC. */
	if (!memblock_mark_nomap(LK_PRIMARY, LK_SIZE))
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
 * isolation. The optional adoption happens at init, never in a sysfs read.
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/kobject.h>
#include <linux/of.h>
#include <linux/sysfs.h>
#include <linux/sizes.h>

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
};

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
		else if (!p->source && addr == LK_FB_RESERVE + pipe * 540 * 4)
			p->source = 2;
		else if (!p->source && addr == LK_PRIMARY)
			p->source = 3;
	}
}

static ssize_t chopin_measure(char *buf, bool adopt)
{
	static const phys_addr_t base[] = {
		0x10006000, 0x10001000, 0x10005000, 0x14116000, 0x1400e000,
		0x14000000, 0x14003000, 0x14100000, 0x14103000,
		0x14001000, 0x14101000,
	};
	void __iomem *regs[ARRAY_SIZE(base)] = {};
	struct chopin_path p[2] = {};
	u32 power = 0, isolated = 1, gates = 0, dsi = 0, mode = 0, height = 0;
	u32 cg0, cg1, cg2, pins, done = 0;
	u32 start = 0, busy = 0, hs = 0, wc = 0, video = 0, states = 0;
	ssize_t ret = -ENOMEM;
	int i, j;

	for (i = 0; i < ARRAY_SIZE(base); i++) {
		regs[i] = ioremap(base[i], SZ_4K);
		if (!regs[i])
			goto out;
	}
	pins = chopin_output(regs[2], 42) | (chopin_output(regs[2], 126) << 1) |
	       (chopin_output(regs[2], 148) << 2);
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
		chopin_layer(regs[5 + j * 2], 4, j, &p[j]);
		if (!(cg0 & BIT(16 + j)))
			chopin_layer(regs[9 + j], 2, j, &p[j]);
	}
	for (i = 0; i < 100 && (gates & 3); i++) {
		usleep_range(450, 600);
		if (!chopin_disp_on(regs[0]) || chopin_disp_isolated(regs[1]) ||
		    cg0 != readl(regs[3] + 0x100) || cg1 != readl(regs[3] + 0x110))
			break;
		for (j = 0; j < 2; j++) {
			u32 line;

			if (!(gates & BIT(j)))
				continue;
			line = readl(regs[6 + j * 2] + 0x12c);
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
	/* Same mask as Xiaomi mtk_dsi_enable. Only adopt a live sync-pulse
	 * stream. Keep LK's PHY, DSC, reset, video and layer configuration.
	 */
	if (adopt && done == 100 && pins == 3 && gates == 15 && !dsi &&
	    mode == 1 && height == LK_HEIGHT && wc && wc <= 3240 &&
	    p[0].changes > 10 && p[1].changes > 10 && p[0].wraps && p[1].wraps &&
	    chopin_disp_on(regs[0]) && !chopin_disp_isolated(regs[1])) {
		u32 ctrl = readl(regs[4] + 0x10);

		if (!(ctrl & (BIT(0) | BIT(1) | BIT(2)))) {
			writel(ctrl | BIT(1), regs[4] + 0x10);
			pr_info("chopin DSI enable readback=%d\n",
				!!(readl(regs[4] + 0x10) & BIT(1)));
		}
	}
report:
	pr_info_ratelimited("chopin stream initial=%u start=%u busy=%u hs=%u wc=%u states=%x video=%u\n",
			    adopt, start, busy, hs, wc, states, video);
	if (!buf) {
		ret = 0;
		goto out;
	}
	ret = sysfs_emit(buf, "power=%u isolated=%u pins=%u gates=%u dsi=%u mode=%u height=%u samples=%u left=%u,%u,%u,%u,%u right=%u,%u,%u,%u,%u\n",
			 power, isolated, pins, gates, dsi, mode, height, done,
			 p[0].enabled, p[0].source, p[0].pitch, p[0].changes, p[0].wraps,
			 p[1].enabled, p[1].source, p[1].pitch, p[1].changes, p[1].wraps);
out:
	for (i = 0; i < ARRAY_SIZE(base); i++)
		if (regs[i])
			iounmap(regs[i]);
	return ret;
}

static ssize_t scanout_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return chopin_measure(buf, false);
}

static struct kobj_attribute chopin_scan = __ATTR(chopin_scanout, 0400, scanout_show, NULL);

static int __init chopin_scan_init(void)
{
	const char *args;

	if (!scanout_ready || !of_property_read_bool(of_root, "xiaomi,chopin-scanout-check"))
		return 0;
	if (of_property_read_bool(of_root, "xiaomi,chopin-adopt-dsi") &&
	    !of_property_read_string(of_chosen, "bootargs", &args) &&
	    strstr(args, "panel_name=dsi_k10a_42_02_0b_dsc_vdo") &&
	    strstr(args, "mtk_drm.panel_opt=0x53,0x42,"))
		chopin_measure(NULL, true);
	return sysfs_create_file(firmware_kobj, &chopin_scan.attr);
}
late_initcall(chopin_scan_init);
