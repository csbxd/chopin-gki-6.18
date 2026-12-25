// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/chopin_cpufreq.h>
#include "chopin_modem_compat.h"

#define SPM_BASE_PA			0x10006000UL
#define INFRACFG_AO_BASE_PA		0x10001000UL
#define TOPCKGEN_BASE_PA		0x10000000UL
#define TOP_CLK_CFG_UPDATE1		0x0008
#define TOP_CLK_CFG_13			0x00e0
#define TOP_CLK_CFG_13_SET		0x00e4
#define TOP_CLK_CFG_13_CLR		0x00e8
#define POWERON_CONFIG_EN		0x0000
#define PWR_STATUS			0x016c
#define MD1_PWR_CON			0x0300
#define MD_EXT_BUCK_ISO_CON		0x0398
#define SPM_PROJECT_CODE		0x0b16U
#define PWR_RST_B			BIT(0)
#define PWR_ON				BIT(2)
#define MD1_PWR_STA_MASK		BIT(0)

#define INFRA_TOPAXI_PROTECTEN_SET		0x02a0
#define INFRA_TOPAXI_PROTECTEN_CLR		0x02a4
#define INFRA_TOPAXI_PROTECTEN_STA1		0x0228
#define INFRA_TOPAXI_PROTECTEN_INFRA_VDNR_SET	0x0b84
#define INFRA_TOPAXI_PROTECTEN_INFRA_VDNR_CLR	0x0b88
#define INFRA_TOPAXI_PROTECTEN_INFRA_VDNR_STA1	0x0b90
#define INFRA_TOPAXI_PROTECTEN_SUB_INFRA_VDNR_SET  0x0bb8
#define INFRA_TOPAXI_PROTECTEN_SUB_INFRA_VDNR_CLR  0x0bbc
#define INFRA_TOPAXI_PROTECTEN_SUB_INFRA_VDNR_STA1 0x0bc4

#define MD1_PROT_STEP1_0_MASK		BIT(7)
#define MD1_PROT_STEP2_0_MASK		(BIT(10) | BIT(21) | BIT(29))
#define MD1_PROT_STEP2_1_MASK		(BIT(6) | BIT(7))

static void __iomem *g_spm_base;
static void __iomem *g_infra_base;
static void __iomem *g_top_base;

static int chopin_md1_map_bases(void)
{
	if (!g_spm_base)
		g_spm_base = ioremap(SPM_BASE_PA, 0x1000);
	if (!g_infra_base)
		g_infra_base = ioremap(INFRACFG_AO_BASE_PA, 0x1000);
	if (!g_top_base)
		g_top_base = ioremap(TOPCKGEN_BASE_PA, 0x1000);
	return (g_spm_base && g_infra_base) ? 0 : -ENOMEM;
}

#define MD1_WAIT(addr, value, cond, delay, limit) do { \
	int err = readl_poll_timeout_atomic(addr, value, cond, delay, limit); \
	if (err) { \
		pr_err("MD1 %s timeout: %s=%#x\n", state ? "on" : "off", #addr, value); \
		return err; \
	} \
} while (0)

int chopin_spm_mtcmos_ctrl_md1(int state)
{
	u32 val;

	if (chopin_md1_map_bases())
		return -ENOMEM;

	writel((SPM_PROJECT_CODE << 16) | BIT(0), g_spm_base + POWERON_CONFIG_EN);

	if (state == 0) {
		writel(MD1_PROT_STEP1_0_MASK, g_infra_base + INFRA_TOPAXI_PROTECTEN_SET);
		MD1_WAIT(g_infra_base + INFRA_TOPAXI_PROTECTEN_STA1, val,
			 (val & MD1_PROT_STEP1_0_MASK) == MD1_PROT_STEP1_0_MASK,
			 10, 50000);
		writel(MD1_PROT_STEP2_0_MASK, g_infra_base + INFRA_TOPAXI_PROTECTEN_INFRA_VDNR_SET);
		MD1_WAIT(g_infra_base + INFRA_TOPAXI_PROTECTEN_INFRA_VDNR_STA1, val,
			 (val & MD1_PROT_STEP2_0_MASK) == MD1_PROT_STEP2_0_MASK,
			 10, 50000);
		writel(MD1_PROT_STEP2_1_MASK, g_infra_base + INFRA_TOPAXI_PROTECTEN_SUB_INFRA_VDNR_SET);
		MD1_WAIT(g_infra_base + INFRA_TOPAXI_PROTECTEN_SUB_INFRA_VDNR_STA1, val,
			 (val & MD1_PROT_STEP2_1_MASK) == MD1_PROT_STEP2_1_MASK,
			 10, 50000);
		writel(readl(g_spm_base + MD1_PWR_CON) & ~PWR_ON, g_spm_base + MD1_PWR_CON);
		MD1_WAIT(g_spm_base + PWR_STATUS, val,
			 !(val & MD1_PWR_STA_MASK), 10, 50000);
		writel(readl(g_spm_base + MD_EXT_BUCK_ISO_CON) | BIT(0),
		       g_spm_base + MD_EXT_BUCK_ISO_CON);
		writel(readl(g_spm_base + MD_EXT_BUCK_ISO_CON) | BIT(1),
		       g_spm_base + MD_EXT_BUCK_ISO_CON);
		writel(readl(g_spm_base + MD1_PWR_CON) & ~PWR_RST_B, g_spm_base + MD1_PWR_CON);
		pr_info("chopin-modem: MD1 MTCMOS powered OFF\n");
	} else {
		writel(readl(g_spm_base + MD_EXT_BUCK_ISO_CON) & ~BIT(0),
		       g_spm_base + MD_EXT_BUCK_ISO_CON);
		writel(readl(g_spm_base + MD_EXT_BUCK_ISO_CON) & ~BIT(1),
		       g_spm_base + MD_EXT_BUCK_ISO_CON);
		writel(readl(g_spm_base + MD1_PWR_CON) | PWR_RST_B, g_spm_base + MD1_PWR_CON);
		writel(readl(g_spm_base + MD1_PWR_CON) | PWR_ON, g_spm_base + MD1_PWR_CON);
		MD1_WAIT(g_spm_base + PWR_STATUS, val,
			 (val & MD1_PWR_STA_MASK) == MD1_PWR_STA_MASK,
			 10, 50000);
		writel(MD1_PROT_STEP2_0_MASK, g_infra_base + INFRA_TOPAXI_PROTECTEN_INFRA_VDNR_CLR);
		writel(MD1_PROT_STEP2_1_MASK, g_infra_base + INFRA_TOPAXI_PROTECTEN_SUB_INFRA_VDNR_CLR);
		writel(MD1_PROT_STEP1_0_MASK, g_infra_base + INFRA_TOPAXI_PROTECTEN_CLR);
		if (g_top_base) {
			/* Ensure dpmaif_main_sel is un-gated at mainpll_d4_d2 (273 MHz) */
			writel(0x00870000U, g_top_base + TOP_CLK_CFG_13_CLR);
			writel(0x00030000U, g_top_base + TOP_CLK_CFG_13_SET);
			writel(BIT(23), g_top_base + TOP_CLK_CFG_UPDATE1);
		}
		pr_info("MD1 on sta=%#x cfg13=%#x\n", val,
			g_top_base ? readl(g_top_base + TOP_CLK_CFG_13) : 0);
	}
	return 0;
}

void chopin_vmd1_pmic_setting_on(void)
{
	/* Restore MT6315 S3 (VMODEM/VNR/VSRAM_MD) + MT6359P VPU (VRFDIG) defaults
	 * via chopin-cpu (serialized with PMIF CPU DVFS lock), matching 4.14.
	 */
	chopin_vmd1_pmic_restore();
}

void chopin_vmd1_pmic_setting_off(void)
{
}

#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/cacheflush.h>

void *vmap_reserved_mem(phys_addr_t start, phys_addr_t size, pgprot_t prot)
{
	long i;
	long page_count;
	unsigned long pfn;
	struct page **pages;
	void *vaddr;

	if (!size)
		return NULL;
	/* For no-map reserved memory (not in struct page memmap), use ioremap_cache/wc directly. */
	if (!pfn_valid(__phys_to_pfn(start))) {
		if (pgprot_val(prot) == pgprot_val(PAGE_KERNEL))
			return ioremap_cache(start, size);
		return ioremap_wc(start, size);
	}
	page_count = DIV_ROUND_UP(size, PAGE_SIZE);
	pages = vmalloc(array_size(page_count, sizeof(struct page *)));
	if (!pages)
		return NULL;
	pfn = __phys_to_pfn(start);
	for (i = 0; i < page_count; i++)
		pages[i] = pfn_to_page(pfn + i);
	vaddr = vmap(pages, page_count, VM_MAP, prot);
	vfree(pages);
	return vaddr;
}

void __inval_dcache_area(void *addr, size_t len)
{
	/* Ensure visibility across AP/MD shared memory; dsb/isb + clean/invalidate via dc civac */
	unsigned long start = (unsigned long)addr & ~63UL;
	unsigned long end = (unsigned long)addr + len;

	while (start < end) {
		asm volatile("dc civac, %0" : : "r"(start) : "memory");
		start += 64;
	}
	asm volatile("dsb sy" : : : "memory");
}

void netif_rx_list_ni(struct list_head *head)
{
	struct sk_buff *skb, *next;

	list_for_each_entry_safe(skb, next, head, list) {
		skb_list_del_init(skb);
		netif_rx(skb);
	}
}

int set_rps_map(struct netdev_rx_queue *queue, unsigned long rps_value)
{
	return 0;
}

bool crystal_exist_status(void)
{
	return chopin_md_crystal_present();
}

void init_md_section_level(enum pbm_kicker kicker)
{
}

void ccmni_clr_flush_timer(void)
{
}

int gpio_set_debounce(unsigned int gpio, unsigned int debounce)
{
	return 0;
}
