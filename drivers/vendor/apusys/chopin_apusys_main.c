// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>

#include "chopin_apu_power.h"
#include "chopin_apu_iommu.h"

extern int mdw_init(void);
extern void mdw_exit(void);
extern int reviser_init(void);
extern void reviser_exit(void);
extern int mnoc_init(void);
extern void mnoc_exit(void);
extern int edma_init(void);
extern void edma_exit(void);
extern int vpu_init(void);
extern void vpu_exit(void);
extern int mdlactl_init(void);
extern void mdlactl_exit(void);

static int __init chopin_apusys_init(void)
{
	int ret;

	pr_info("chopin-apusys: initializing MT6893 APUSYS NPU "
		"(Power + IOMMU + Midware + Reviser + MNOC + EDMA + VPU + MDLA)\n");

	/* 1. Power controller must bind "mediatek,apusys_power" first */
	ret = chopin_apu_power_init();
	if (ret) {
		pr_err("chopin-apusys: power init failed: %d\n", ret);
		return ret;
	}

	/* 2. Real APU IOMMU (19010000/19015000) registers IOMMU power callback */
	ret = chopin_apu_iommu_init();
	if (ret) {
		pr_err("chopin-apusys: iommu init failed: %d\n", ret);
		goto err_power;
	}

	/* 3. Midware (/dev/apusys) */
	ret = mdw_init();
	if (ret) {
		pr_err("chopin-apusys: mdw init failed: %d\n", ret);
		goto err_iommu;
	}

	/* 4. Reviser & MNOC (depend on bound apusys_power & APU IOMMU) */
	ret = reviser_init();
	if (ret)
		goto err_mdw;
	ret = mnoc_init();
	if (ret)
		goto err_reviser;

	/* 5. Compute engines: EDMA, VPU 4.0 (3-core), MDLA 2.1 (2-core) */
	ret = edma_init();
	if (ret)
		goto err_mnoc;
	ret = vpu_init();
	if (ret)
		goto err_edma;
	ret = mdlactl_init();
	if (ret)
		goto err_vpu;

	pr_info("chopin-apusys: MT6893 APUSYS NPU initialization complete\n");
	return 0;

err_vpu:
	vpu_exit();
err_edma:
	edma_exit();
err_mnoc:
	mnoc_exit();
err_reviser:
	reviser_exit();
err_mdw:
	mdw_exit();
err_iommu:
	chopin_apu_iommu_exit();
err_power:
	chopin_apu_power_exit();
	return ret;
}

static void __exit chopin_apusys_exit(void)
{
	mdlactl_exit();
	vpu_exit();
	edma_exit();
	mnoc_exit();
	reviser_exit();
	mdw_exit();
	chopin_apu_iommu_exit();
	chopin_apu_power_exit();
}

module_init(chopin_apusys_init);
module_exit(chopin_apusys_exit);
MODULE_IMPORT_NS("DMA_BUF");
MODULE_DESCRIPTION("Chopin MT6893 APUSYS NPU Driver (Real Power + Real IOMMU + VPU 4.0 + MDLA 2.1 + EDMA + Reviser + MNOC + Midware)");
MODULE_LICENSE("GPL");
