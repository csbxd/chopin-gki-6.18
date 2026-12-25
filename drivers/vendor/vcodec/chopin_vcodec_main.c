// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/miscdevice.h>
extern struct miscdevice chopin_mdp_sync_dev;

extern struct platform_driver chopin_vcodec_clk_driver;
extern struct platform_driver mtk_vcu_driver;
extern struct platform_driver mtk_vcodec_dec_driver;
extern struct platform_driver mtk_vcodec_enc_driver;

static int __init chopin_vcodec_init(void)
{
	int ret;

	pr_info("chopin-vcodec: registering VCU + VDEC + VENC\n");
	ret = platform_driver_register(&chopin_vcodec_clk_driver);
	if (ret) {
		pr_err("chopin-vcodec: clk_drv register failed: %d\n", ret);
		return ret;
	}
	ret = platform_driver_register(&mtk_vcu_driver);
	if (ret) {
		pr_err("chopin-vcodec: mtk_vcu_driver register failed: %d\n", ret);
		goto err_vcu;
	}
	ret = platform_driver_register(&mtk_vcodec_dec_driver);
	if (ret) {
		pr_err("chopin-vcodec: dec register failed: %d\n", ret);
		goto err_dec;
	}
	ret = platform_driver_register(&mtk_vcodec_enc_driver);
	if (ret) {
		pr_err("chopin-vcodec: enc register failed: %d\n", ret);
		goto err_enc;
	}
	ret = misc_register(&chopin_mdp_sync_dev);
	if (ret) {
		platform_driver_unregister(&mtk_vcodec_enc_driver);
		goto err_enc;
	}
	pr_info("chopin-vcodec: all 4 drivers registered\n");
	return 0;
err_enc:
	platform_driver_unregister(&mtk_vcodec_dec_driver);
err_dec:
	platform_driver_unregister(&mtk_vcu_driver);
err_vcu:
	platform_driver_unregister(&chopin_vcodec_clk_driver);
	return ret;
}

static void __exit chopin_vcodec_exit(void)
{
	misc_deregister(&chopin_mdp_sync_dev);
	platform_driver_unregister(&mtk_vcodec_enc_driver);
	platform_driver_unregister(&mtk_vcodec_dec_driver);
	platform_driver_unregister(&mtk_vcu_driver);
	platform_driver_unregister(&chopin_vcodec_clk_driver);
}

module_init(chopin_vcodec_init);
module_exit(chopin_vcodec_exit);
MODULE_DESCRIPTION("Chopin MT6893 VCU + V4L2 VDEC/VENC Hardware Codec Driver");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("DMA_BUF");
