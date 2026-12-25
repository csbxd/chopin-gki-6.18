// SPDX-License-Identifier: GPL-2.0-only
/* The vendor AAudio mixer ABI returns a process-local descriptor for each
 * direction. Back both 24 KiB rings with the AFE's coherent DMA allocator.
 */
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/kref.h>
#include <linux/mutex.h>
#include "mtk-mmap-ion.h"

struct audio_ring {
	struct device *dev;
	void *area;
	dma_addr_t addr;
	struct kref ref;
};

static DEFINE_MUTEX(rings_lock);
static struct audio_ring *rings[2];

static int ring_mmap(struct dma_buf *buf, struct vm_area_struct *vma)
{
	struct audio_ring *r = buf->priv;

	return dma_mmap_coherent(r->dev, vma, r->area, r->addr, buf->size);
}

/* This ABI maps CPU clients only. No unrelated DMA masters. */
static struct sg_table *ring_map(struct dma_buf_attachment *attach,
				 enum dma_data_direction dir)
{
	return ERR_PTR(-EOPNOTSUPP);
}

static void ring_unmap(struct dma_buf_attachment *attach, struct sg_table *sg,
		       enum dma_data_direction dir)
{
}

static void audio_ring_free(struct kref *ref)
{
	struct audio_ring *r = container_of(ref, struct audio_ring, ref);

	dma_free_coherent(r->dev, MMAP_BUFFER_SIZE, r->area, r->addr);
	put_device(r->dev);
	kfree(r);
}

static void ring_release(struct dma_buf *buf)
{
	struct audio_ring *r = buf->priv;

	kref_put(&r->ref, audio_ring_free);
}

static const struct dma_buf_ops ring_ops = {
	.mmap = ring_mmap,
	.map_dma_buf = ring_map,
	.unmap_dma_buf = ring_unmap,
	.release = ring_release,
};

static void rings_drop_locked(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(rings); ++i) {
		if (rings[i])
			kref_put(&rings[i]->ref, audio_ring_free);
		rings[i] = NULL;
	}
}

static void rings_drop(void *unused)
{
	mutex_lock(&rings_lock);
	rings_drop_locked();
	mutex_unlock(&rings_lock);
}

int chopin_rings_init(struct device *dev)
{
	int i;

	mutex_lock(&rings_lock);
	if (rings[0]) {
		mutex_unlock(&rings_lock);
		return -EBUSY;
	}
	for (i = 0; i < ARRAY_SIZE(rings); ++i) {
		struct audio_ring *r = kzalloc(sizeof(*r), GFP_KERNEL);

		if (!r)
			goto fail;
		r->area = dma_alloc_coherent(dev, MMAP_BUFFER_SIZE, &r->addr, GFP_KERNEL);
		if (!r->area) {
			kfree(r);
			goto fail;
		}
		r->dev = get_device(dev);
		kref_init(&r->ref);
		rings[i] = r;
	}
	mutex_unlock(&rings_lock);
	return devm_add_action_or_reset(dev, rings_drop, NULL);
fail:
	rings_drop_locked();
	mutex_unlock(&rings_lock);
	return -ENOMEM;
}

/* Export in the calling HAL's credential context. Each file owns one
 * reference, independent of devres and of other exports of the same ring.
 */
static int ring_fd(unsigned int index)
{
	DEFINE_DMA_BUF_EXPORT_INFO(info);
	struct audio_ring *r;
	struct dma_buf *buf;
	int fd;

	mutex_lock(&rings_lock);
	r = rings[index];
	if (r)
		kref_get(&r->ref);
	mutex_unlock(&rings_lock);
	if (!r)
		return -ENODEV;

	info.priv = r;
	info.ops = &ring_ops;
	info.size = MMAP_BUFFER_SIZE;
	info.flags = O_RDWR;
	buf = dma_buf_export(&info);
	if (IS_ERR(buf)) {
		kref_put(&r->ref, audio_ring_free);
		return PTR_ERR(buf);
	}
	fd = dma_buf_fd(buf, O_CLOEXEC);
	if (fd < 0)
		dma_buf_put(buf);
	return fd;
}

int mtk_get_mmap_dl_fd(void)
{
	return ring_fd(0);
}

int mtk_get_mmap_ul_fd(void)
{
	return ring_fd(1);
}

void mtk_get_mmap_dl_buffer(unsigned long *addr, void **area)
{
	mutex_lock(&rings_lock);
	*area = rings[0] ? rings[0]->area : NULL;
	*addr = rings[0] ? rings[0]->addr : 0;
	mutex_unlock(&rings_lock);
}

void mtk_get_mmap_ul_buffer(unsigned long *addr, void **area)
{
	mutex_lock(&rings_lock);
	*area = rings[1] ? rings[1]->area : NULL;
	*addr = rings[1] ? rings[1]->addr : 0;
	mutex_unlock(&rings_lock);
}

MODULE_IMPORT_NS("DMA_BUF");
