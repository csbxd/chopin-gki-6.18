// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include <linux/kernel.h>

extern int ccci_util_init(void);
extern int ccci_init(void);
extern int modem_cd_init(void);

static int __init chopin_modem_init(void)
{
	int ret;

	pr_info("chopin-modem: initializing MT6893 CCCI/DPMAIF/CCMNI stack\n");
	ret = ccci_util_init();
	if (ret) {
		pr_err("chopin-modem: ccci_util_init failed: %d\n", ret);
		return ret;
	}
	ret = ccci_init();
	if (ret) {
		pr_err("chopin-modem: ccci_init failed: %d\n", ret);
		return ret;
	}
	ret = modem_cd_init();
	if (ret) {
		pr_err("chopin-modem: modem_cd_init failed: %d\n", ret);
		return ret;
	}
	pr_info("chopin-modem: initialized cleanly\n");
	return 0;
}

static void __exit chopin_modem_exit(void)
{
	pr_info("chopin-modem: exit\n");
}

module_init(chopin_modem_init);
module_exit(chopin_modem_exit);
MODULE_DESCRIPTION("Chopin MT6893 CCCI / DPMAIF / CCMNI Modem Driver");
MODULE_LICENSE("GPL");
