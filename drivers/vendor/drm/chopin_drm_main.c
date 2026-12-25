// SPDX-License-Identifier: GPL-2.0-only
/*
 * Chopin (Redmi Note 10 Pro 5G, MT6893/MT6891) Native MediaTek DRM Driver
 * Combines:
 *  - Real MMSYS CG & SCP_SYS_DIS MTCMOS clock/power providers + SMI LARB0/1 helper
 *  - Real LM36273 backlight/bias I2C driver (cooperating cleanly with I2C6 battery.c)
 *  - K10A CSOT (42-02-0b) & Tianma (36-02-0a) DSC video panel drivers
 *  - Xiaomi mi_disp (/dev/mi_display/disp_feature)
 *  - Full MT6893 MediaTek DRM (OVL/RDMA/WDMA/RSZ/DSC/MERGE/PQ/DSI/MIPI-TX/CMDQ/M4U)
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/fwnode.h>
#include <drm/drm_mipi_dsi.h>
#include "mediatek/mi_disp/mi_disp_feature.h"
#include "mediatek/mi_disp/mi_disp_log.h"

static int drm_stage = 99;
module_param(drm_stage, int, 0644);
extern void chopin_quiesce_lk_dma(void);
int chopin_drm_bind_stage = 99;
int chopin_drm_max_drv = 99;
module_param_named(max_drv, chopin_drm_max_drv, int, 0644);
module_param_named(bind_stage, chopin_drm_bind_stage, int, 0644);


static void chopin_unblock_panel_suppliers(void)
{
	static const char *const compats[] = {
		"willsemi,wl2866d1", "willsemi,wl2866d2",
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(compats); i++) {
		struct device_node *np = of_find_compatible_node(NULL, NULL, compats[i]);

		if (np) {
			fwnode_dev_initialized(&np->fwnode, true);
			pr_info("chopin-drm: marked %pOF initialized for fw_devlink\n", np);
			of_node_put(np);
		}
	}
}

static int __init chopin_drm_init(void)
{
	int ret;

	pr_info("chopin-drm: initializing native MT6893 DRM + K10A panels + mi_disp\n");

	/* 1. Register MMSYS & SCP_SYS_DIS clock providers BEFORE sub-drivers probe */
	ret = chopin_disp_clk_pwr_init();
	if (ret) {
		pr_err("chopin-drm: disp clk/pwr init failed: %d\n", ret);
		return ret;
	}

	if (drm_stage < 2) return 0;
	pr_info("chopin-drm: stage 2 lm36273\n");
	/* 2. Register LM36273 I2C backlight/bias driver (if exposed on I2C6) */
	ret = chopin_lm36273_init();
	if (ret)
		pr_warn("chopin-drm: lm36273 init returned %d (continuing)\n", ret);

	if (drm_stage < 3) return 0;
	pr_info("chopin-drm: stage 3 mi_disp\n");
	/* 3. Register Xiaomi mi_disp core/feature/log (/dev/mi_display/disp_feature) */
	mi_disp_feature_init();
	mi_disp_log_init();

	if (drm_stage < 4) return 0;
	pr_info("chopin-drm: stage 4 panels\n");
	chopin_unblock_panel_suppliers();
	/* 4. Register K10A MIPI DSI panel drivers before DSI host probes */
	ret = mipi_dsi_driver_register(&k10a_42_02_0b_lcm_driver);
	if (ret) {
		pr_err("chopin-drm: k10a CSOT panel register failed: %d\n", ret);
		goto err_csot;
	}
	ret = mipi_dsi_driver_register(&k10a_36_02_0a_lcm_driver);
	if (ret) {
		pr_err("chopin-drm: k10a Tianma panel register failed: %d\n", ret);
		goto err_tianma;
	}

	if (drm_stage < 5) return 0;
	pr_info("chopin-drm: stage 5 mtk_drm drivers\n");
	chopin_quiesce_lk_dma();
	/* 5. Register all MTK DRM platform drivers (mipi_tx -> ddp -> dsi -> drm master) */
	ret = chopin_mtk_drm_register_drivers();
	if (ret) {
		pr_err("chopin-drm: mtk_drm driver registration failed: %d\n", ret);
		goto err_drm;
	}

	pr_info("chopin-drm: all display sub-drivers registered\n");
	return 0;

err_drm:
	mipi_dsi_driver_unregister(&k10a_36_02_0a_lcm_driver);
err_tianma:
	mipi_dsi_driver_unregister(&k10a_42_02_0b_lcm_driver);
err_csot:
	chopin_lm36273_exit();
	chopin_disp_clk_pwr_exit();
	return ret;
}

static void __exit chopin_drm_exit(void)
{
	chopin_mtk_drm_unregister_drivers();
	mipi_dsi_driver_unregister(&k10a_36_02_0a_lcm_driver);
	mipi_dsi_driver_unregister(&k10a_42_02_0b_lcm_driver);
	chopin_lm36273_exit();
	chopin_disp_clk_pwr_exit();
}

module_init(chopin_drm_init);
module_exit(chopin_drm_exit);
MODULE_AUTHOR("MediaTek / Xiaomi / Chopin GKI 6.18 Port");
MODULE_DESCRIPTION("Chopin MT6893 Native MediaTek DRM + K10A DSC Panels + mi_disp");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("DMA_BUF");
