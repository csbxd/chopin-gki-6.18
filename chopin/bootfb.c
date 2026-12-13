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
