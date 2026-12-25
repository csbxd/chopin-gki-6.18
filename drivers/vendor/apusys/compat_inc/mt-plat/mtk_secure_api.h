/* SPDX-License-Identifier: GPL-2.0 */
#ifndef CHOPIN_MTK_SECURE_API_H
#define CHOPIN_MTK_SECURE_API_H

#include <linux/arm-smccc.h>
#include <linux/types.h>

/*
 * Verified ARM64 SiP SMC IDs from MT6893 4.14 mtk_secure_api.h:
 *   MTK_SIP_SMC_AARCH_BIT       = 0x40000000
 *   MTK_SIP_APUSYS_MNOC_CONTROL = 0x82000519 | 0x40000000 = 0xC2000519
 *   MTK_SIP_APUSYS_CONTROL      = 0x8200051E | 0x40000000 = 0xC200051E
 *   MTK_SIP_APUPWR_CONTROL      = 0x82000526 | 0x40000000 = 0xC2000526
 */
#define MTK_SIP_SMC_AARCH_BIT        0x40000000UL
#define MTK_SIP_APUSYS_MNOC_CONTROL  (0x82000519UL | MTK_SIP_SMC_AARCH_BIT)
#define MTK_SIP_APUSYS_CONTROL       (0x8200051EUL | MTK_SIP_SMC_AARCH_BIT)
#define MTK_SIP_APUPWR_CONTROL       (0x82000526UL | MTK_SIP_SMC_AARCH_BIT)

static inline size_t mt_secure_call(size_t fn, size_t a0, size_t a1,
				    size_t a2, size_t a3)
{
	struct arm_smccc_res res;

	arm_smccc_smc(fn, a0, a1, a2, a3, 0, 0, 0, &res);
	return res.a0;
}

static inline size_t mt_secure_call_ret2(size_t fn, size_t a0, size_t a1,
					 size_t a2, size_t a3, size_t *r1)
{
	struct arm_smccc_res res;

	arm_smccc_smc(fn, a0, a1, a2, a3, 0, 0, 0, &res);
	if (r1)
		*r1 = res.a1;
	return res.a0;
}

#endif /* CHOPIN_MTK_SECURE_API_H */
