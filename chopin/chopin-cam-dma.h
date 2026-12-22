/* SPDX-License-Identifier: GPL-2.0-only */
/* All camera clients use the same verified ACK region-2 DMA domain.
 * Do not touch the framebuffer clients or manipulate page tables.
 */
#ifndef CHOPIN_CAM_DMA_H
#define CHOPIN_CAM_DMA_H
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/scatterlist.h>

/* mt8192_multi_dom[2] in the paired ACK uses MTK_IOMMU_IOVA_SZ_4G.
 * Every nominal 4 GiB region ends with an unmapped 8 MiB gap.
 */
#define CAM_DMA_START	0x200000000ULL
#define CAM_DMA_LIMIT	(0x300000000ULL - SZ_8M)
#define CCU_DDR_START	0x240000000ULL
#define CCU_CTRL_START	0x244000000ULL

static struct iommu_domain *camera_domain(struct device *dev, u64 base)
{
	struct iommu_domain *dom = iommu_get_domain_for_dev(dev);
	u64 end = base == CAM_DMA_START ? CAM_DMA_LIMIT : base + SZ_64M;

	if ((base != CAM_DMA_START && base != CCU_DDR_START && base != CCU_CTRL_START) ||
	    !dom || !iommu_is_dma_domain(dom) ||
	    dom->geometry.aperture_start != base ||
	    dom->geometry.aperture_end != end - 1 ||
	    !dom->geometry.force_aperture)
		return NULL;
	return dom;
}

static struct iommu_domain *mdp_domain(struct device *dev)
{
	return camera_domain(dev, CAM_DMA_START);
}

static int mdp_endpoint_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct cam *cam;
	struct cam_mdp *m;
	struct iommu_domain *domain;
	u64 base = CAM_DMA_START;
	int rc;

	if (!dev->parent || !of_device_is_compatible(dev->parent->of_node,
						   "xiaomi,chopin-camera-id-v1"))
		return -ENODEV;
	cam = dev_get_drvdata(dev->parent);
	if (!cam || !cam->receiver)
		return -ENODEV;
	m = cam->receiver->mdp;
	if (!m || !READ_ONCE(m->allowed) || !m->inspected)
		return -EHOSTDOWN;
	m->probes++;
	domain = iommu_get_domain_for_dev(dev);
	if (!domain)
		return m->probe_result = -ENXIO;
	if (of_device_is_compatible(dev->of_node, "xiaomi,k10a-ccu-ddr"))
		base = CCU_DDR_START;
	else if (of_device_is_compatible(dev->of_node, "xiaomi,k10a-ccu-ctrl"))
		base = CCU_CTRL_START;
	m->geometry = iommu_is_dma_domain(domain) |
		      ((domain->geometry.aperture_start == base) << 1) |
		      ((domain->geometry.aperture_end ==
		       (base == CAM_DMA_START ? CAM_DMA_LIMIT : base + SZ_64M) - 1) << 2) |
		      (!!domain->geometry.force_aperture << 3);
	if (!camera_domain(dev, base))
		return m->probe_result = -ERANGE;
	rc = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(34));
	if (rc)
		return m->probe_result = rc;
	dma_set_max_seg_size(dev, SZ_64M);
	rc = devm_pm_runtime_enable(dev);
	if (rc)
		return m->probe_result = rc;
	m->probe_result = 0;
	platform_set_drvdata(pdev, m);
	return 0;
}

static const struct of_device_id endpoint_ids[] = {
	{ .compatible = "xiaomi,k10a-camera-port416" },
	{ .compatible = "xiaomi,k10a-camera-raw-a" },
	{ .compatible = "xiaomi,k10a-camera-raw-b" },
	{ .compatible = "xiaomi,k10a-camera-raw-c" },
	{ .compatible = "xiaomi,k10a-camera-camsv" },
	{ .compatible = "xiaomi,k10a-camera-dip-a" },
	{ .compatible = "xiaomi,k10a-camera-mdp-even" },
	{ .compatible = "xiaomi,k10a-camera-mdp-odd" },
	{ .compatible = "xiaomi,k10a-camera-dip-b" },
	{ .compatible = "xiaomi,k10a-camera-ipe-rsc" },
	{ .compatible = "xiaomi,k10a-ccu-ddr" },
	{ .compatible = "xiaomi,k10a-ccu-ctrl" },
	{}
};
MODULE_DEVICE_TABLE(of, endpoint_ids);

static struct platform_driver endpoint_driver = {
	.probe = mdp_endpoint_probe,
	.driver = { .name = "chopin-camera-dma", .of_match_table = endpoint_ids,
		    .suppress_bind_attrs = true, .probe_type = PROBE_FORCE_SYNCHRONOUS },
};

static void mdp_endpoint_drop(void *arg)
{
	struct cam_mdp *m = arg;

	if (m->endpoint) {
		of_platform_device_destroy(&m->endpoint->dev, NULL);
		m->endpoint = NULL;
	}
}

static bool mdp_handoff_ok(const struct cam_mdp *m)
{
	/* VCodec may have initialized the shared MMU, but the camera
	 * port must still be in bank 0 with its LARB initially gated.
	 */
	if (m->port != 1 || !(m->before[2] & BIT(0)) || m->tvd_khz != 594000)
		return false;
	if (!m->preexisting)
		return !m->irq && !m->bus && m->ctl == 0x1000;
	return of_property_read_bool(of_root, "xiaomi,chopin-native-drm") &&
	       m->irq == 0x3fff && m->bus == 0x4514 && m->ctl == 0x1020;
}

static int mdp_endpoint_start(struct cam_mdp *m)
{
	struct device *parent = m->r->cam->dev;
	struct device_node *node;
	struct device *dev;
	int rc;

	if (!m->inspected || !m->allowed || !mdp_powered(m->r))
		return -EHOSTDOWN;
	m->stage = 11;
	if (!m->endpoint) {
		if (!mdp_handoff_ok(m))
			return -EBUSY;
		node = of_get_child_by_name(parent->of_node, "camera-dma");
		if (!node)
			return -ENODEV;
		m->endpoint = of_platform_device_create(node, NULL, parent);
		of_node_put(node);
		if (!m->endpoint)
			return -ENODEV;
		rc = devm_add_action_or_reset(parent, mdp_endpoint_drop, m);
		if (rc)
			return rc;
	}
	dev = &m->endpoint->dev;
	m->stage = 12;
	if (dev_get_drvdata(dev) != m) {
		rc = device_attach(dev);
		if (rc <= 0 || dev_get_drvdata(dev) != m)
			return rc < 0 ? rc : -ENXIO;
	}
	if (!mdp_domain(dev))
		return -EHOSTDOWN;
	m->stage = 13;
	rc = pm_runtime_resume_and_get(dev);
	if (rc < 0)
		return rc;
	m->pm_on = true;
	m->stage = 14;
	m->bus = readl(m->common + 0x220);
	m->port = readl(m->larb + 0x380);
	m->ctl = readl(m->iommu + 0x110);
	m->irq = readl(m->iommu + 0x124);
	if (!readl(m->iommu) || !m->irq || m->bus != 0x4514 || (m->port & 0xff01) != 0xaa01)
		return -EIO;
	m->bound = true;
	return 0;
}

static int mdp_endpoint_stop(struct cam_mdp *m)
{
	int rc = 0;

	if (m->pm_on) {
		rc = pm_runtime_put_sync_suspend(&m->endpoint->dev);
		m->pm_on = false;
	}
	return rc < 0 ? rc : 0;
}

struct camera_mapping {
	struct dma_buf_attachment *attachment;
	struct sg_table *sgt;
	dma_addr_t start;
};

static void mdp_unmap_buf(struct camera_mapping *win)
{
	struct dma_buf_attachment *a = win->attachment;

	dma_buf_unmap_attachment_unlocked(a, win->sgt, DMA_BIDIRECTIONAL);
	dma_buf_detach(a->dmabuf, a);
	memset(win, 0, sizeof(*win));
}

/* Region 2 contains two separate 64 MiB CCU windows. The DMA allocator
 * must leave those windows unused. HAL buffers must also be contiguous
 * in the device domain even when the underlying pages are scattered.
 */
static bool mdp_iova_ok(u64 addr, size_t size)
{
	if (!size || size > SZ_64M || !IS_ALIGNED(addr | size, PAGE_SIZE))
		return false;
	if (addr < CAM_DMA_START || addr > CAM_DMA_LIMIT - size)
		return false;
	return addr + size <= 0x240000000ULL || addr >= 0x248000000ULL;
}

static bool camera_range_ok(u64 base, u64 start, size_t length)
{
	if (base == CAM_DMA_START)
		return mdp_iova_ok(start, length);
	return (base == CCU_DDR_START || base == CCU_CTRL_START) &&
	       length && length <= SZ_64M && IS_ALIGNED(start | length, PAGE_SIZE) &&
	       start >= base && start <= base + SZ_64M - length;
}

static int camera_map_for(struct cam_mdp *m, struct device *dev,
			  struct dma_buf *buf, struct camera_mapping *win, u64 base)
{
	struct dma_buf_attachment *a;
	struct iommu_domain *domain, *main;
	struct scatterlist *sg;
	struct sg_table *sgt;
	size_t pos = 0;
	unsigned int i;

	if (!m->bound || !m->pm_on || !m->allowed || !mdp_powered(m->r))
		return -EHOSTDOWN;
	domain = camera_domain(dev, base);
	main = mdp_domain(&m->endpoint->dev);
	if (!domain || !main || ((domain == main) != (base == CAM_DMA_START)) ||
	    (readl(m->larb + 0x380) & 0xff01) != 0xaa01)
		return -EXDEV;
	a = dma_buf_attach(buf, dev);
	if (IS_ERR(a))
		return PTR_ERR(a);
	sgt = dma_buf_map_attachment_unlocked(a, DMA_BIDIRECTIONAL);
	if (IS_ERR(sgt)) {
		dma_buf_detach(buf, a);
		return PTR_ERR(sgt);
	}
	win->attachment = a;
	win->sgt = sgt;
	if (!sgt->nents || !sgt->sgl)
		goto mismatch;
	win->start = sg_dma_address(sgt->sgl);
	if (!camera_range_ok(base, win->start, buf->size))
		goto mismatch;
	for_each_sgtable_dma_sg(sgt, sg, i) {
		if (sg_dma_address(sg) != win->start + pos || sg_dma_len(sg) > buf->size - pos)
			goto mismatch;
		pos += sg_dma_len(sg);
	}
	if (pos != buf->size)
		goto mismatch;
	pos = 0;
	for_each_sgtable_sg(sgt, sg, i) {
		size_t off;

		if (sg->offset || !IS_ALIGNED(sg->length, PAGE_SIZE) || sg->length > buf->size - pos)
			goto mismatch;
		for (off = 0; off < sg->length; off += PAGE_SIZE) {
			if (iommu_iova_to_phys(domain, win->start + pos) != sg_phys(sg) + off ||
			    (domain != main && iommu_iova_to_phys(main, win->start + pos) != sg_phys(sg) + off))
				goto mismatch;
			pos += PAGE_SIZE;
		}
	}
	if (pos != buf->size)
		goto mismatch;
	m->pages += pos >> PAGE_SHIFT;
	m->maps++;
	return 0;
mismatch:
	mdp_unmap_buf(win);
	return -ERANGE;
}

static int mdp_map_for(struct cam_mdp *m, struct device *dev,
		       struct dma_buf *buf, struct camera_mapping *win)
{
	return camera_map_for(m, dev, buf, win, CAM_DMA_START);
}

static int mdp_map_buf(struct cam_mdp *m, struct dma_buf *buf, struct camera_mapping *win)
{
	return mdp_map_for(m, &m->endpoint->dev, buf, win);
}

static int camera_test_for(struct cam_mdp *m, struct device *dev, u64 base)
{
	struct camera_mapping win = {};
	struct dma_heap *heap;
	struct dma_buf *buf;
	struct iommu_domain *domain;
	int rc;

	m->stage = 15;
	heap = dma_heap_find("system");
	if (!heap)
		return -ENODEV;
	buf = dma_heap_buffer_alloc(heap, SZ_16K, O_RDWR | O_CLOEXEC, 0);
	dma_heap_put(heap);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	m->stage = 16;
	rc = camera_map_for(m, dev, buf, &win, base);
	if (!rc) {
		dma_addr_t start = win.start;
		struct iommu_domain *main = mdp_domain(&m->endpoint->dev);
		int i;

		m->stage = 17;
		mdp_unmap_buf(&win);
		domain = camera_domain(dev, base);
		for (i = 0; i < SZ_16K; i += PAGE_SIZE)
			if (!domain || !main || iommu_iova_to_phys(domain, start + i) ||
			    (domain != main && iommu_iova_to_phys(main, start + i)))
				rc = -EIO;
	}
	dma_buf_put(buf);
	if (!rc)
		m->tests++;
	return rc;
}

static int mdp_test_for(struct cam_mdp *m, struct device *dev)
{
	return camera_test_for(m, dev, CAM_DMA_START);
}

static int mdp_selftest(struct cam_mdp *m)
{
	return mdp_test_for(m, &m->endpoint->dev);
}
#endif
