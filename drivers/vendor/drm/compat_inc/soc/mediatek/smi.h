#ifndef _CHOPIN_SOC_MTK_SMI_H_
#define _CHOPIN_SOC_MTK_SMI_H_
#include <linux/device.h>
#include <linux/pm_runtime.h>
static inline int mtk_smi_larb_get(struct device *larbdev)
{
	return larbdev ? pm_runtime_resume_and_get(larbdev) : 0;
}
static inline void mtk_smi_larb_put(struct device *larbdev)
{
	if (larbdev)
		pm_runtime_put_sync(larbdev);
}
#endif
