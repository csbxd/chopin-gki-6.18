#ifndef _CHOPIN_MT_IOMMU_H_
#define _CHOPIN_MT_IOMMU_H_
#include "dt-bindings/memory/mt6885-larb-port.h"
enum mtk_iommu_callback_ret_t {
	MTK_IOMMU_CALLBACK_HANDLED,
	MTK_IOMMU_CALLBACK_NOT_HANDLED,
};
typedef enum mtk_iommu_callback_ret_t (*mtk_iommu_fault_callback_t)(
	int port, unsigned long mva, void *cb_data);
static inline int mtk_iommu_register_fault_callback(int port,
	mtk_iommu_fault_callback_t fn, void *cb_data) { return 0; }
static inline int mtk_iommu_unregister_fault_callback(int port) { return 0; }
static inline int mtk_iommu_iova_to_pa(struct device *dev, dma_addr_t iova, phys_addr_t *pa)
{
	struct iommu_domain *dom = dev ? iommu_get_domain_for_dev(dev) : NULL;
	if (!dom || !pa) return -EINVAL;
	*pa = iommu_iova_to_phys(dom, iova);
	return *pa ? 0 : -ENOENT;
}
#endif
