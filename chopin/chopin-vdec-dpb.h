/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_VDEC_DPB_H
#define CHOPIN_VDEC_DPB_H
#include <linux/refcount.h>

/* MT6893 can display a CAPTURE frame before the decoder releases its
 * reference. 4.14 ION kept the IOVA valid for the life of the backing
 * buffer. Here the IOVA belongs to the specific vb2-dc attachment.
 * Keep that exact mapping, including its cookie and vmap, until both
 * vb2 and the hardware DPB have dropped it. No session-wide frame cache.
 */
struct chopin_capture {
	struct dma_buf *dbuf;
	void *dc;
	refcount_t refs;
	bool mapped;
};

static void *chopin_capture_new(void *dc, struct dma_buf *dbuf)
{
	struct chopin_capture *plane;

	if (IS_ERR_OR_NULL(dc))
		return dc;
	plane = kzalloc(sizeof(*plane), GFP_KERNEL);
	if (!plane) {
		if (dbuf)
			vb2_dma_contig_memops.detach_dmabuf(dc);
		else
			vb2_dma_contig_memops.put(dc);
		return ERR_PTR(-ENOMEM);
	}
	plane->dc = dc;
	plane->dbuf = dbuf;
	if (dbuf)
		get_dma_buf(dbuf);
	refcount_set(&plane->refs, 1);
	return plane;
}

static void *chopin_capture_alloc(struct vb2_buffer *vb, struct device *dev,
				   unsigned long size)
{
	return chopin_capture_new(vb2_dma_contig_memops.alloc(vb, dev, size), NULL);
}

static void *chopin_capture_attach(struct vb2_buffer *vb, struct device *dev,
				    struct dma_buf *dbuf, unsigned long size)
{
	return chopin_capture_new(vb2_dma_contig_memops.attach_dmabuf(vb, dev, dbuf, size),
				   dbuf);
}

static int chopin_capture_map(void *priv)
{
	struct chopin_capture *plane = priv;
	int rc;

	if (plane->mapped)
		return 0;
	rc = vb2_dma_contig_memops.map_dmabuf(plane->dc);
	if (!rc)
		plane->mapped = true;
	return rc;
}

static void chopin_capture_unmap(void *priv)
{
	struct chopin_capture *plane = priv;

	/* vb2 calls unmap immediately before detach. A concurrent DPB
	 * release cannot free the object while vb2 still owns its ref.
	 */
	if (plane->mapped && refcount_read(&plane->refs) == 1) {
		vb2_dma_contig_memops.unmap_dmabuf(plane->dc);
		plane->mapped = false;
	}
}

static void chopin_capture_put(void *priv)
{
	struct chopin_capture *plane = priv;

	if (!refcount_dec_and_test(&plane->refs))
		return;
	if (plane->dbuf) {
		if (plane->mapped)
			vb2_dma_contig_memops.unmap_dmabuf(plane->dc);
		vb2_dma_contig_memops.detach_dmabuf(plane->dc);
		dma_buf_put(plane->dbuf);
	} else {
		vb2_dma_contig_memops.put(plane->dc);
	}
	kfree(plane);
}

static void *chopin_dc_priv(void *priv)
{
	return ((struct chopin_capture *)priv)->dc;
}

static void *chopin_capture_cookie(struct vb2_buffer *vb, void *priv)
{
	return vb2_dma_contig_memops.cookie(vb, chopin_dc_priv(priv));
}

static void *chopin_capture_vaddr(struct vb2_buffer *vb, void *priv)
{
	return vb2_dma_contig_memops.vaddr(vb, chopin_dc_priv(priv));
}

static void chopin_capture_prepare(void *priv)
{
	vb2_dma_contig_memops.prepare(chopin_dc_priv(priv));
}

static void chopin_capture_finish(void *priv)
{
	vb2_dma_contig_memops.finish(chopin_dc_priv(priv));
}

static unsigned int chopin_capture_users(void *priv)
{
	return vb2_dma_contig_memops.num_users(chopin_dc_priv(priv));
}

static int chopin_capture_mmap(void *priv, struct vm_area_struct *vma)
{
	return vb2_dma_contig_memops.mmap(chopin_dc_priv(priv), vma);
}

static struct dma_buf *chopin_capture_export(struct vb2_buffer *vb, void *priv,
					      unsigned long flags)
{
	return vb2_dma_contig_memops.get_dmabuf(vb, chopin_dc_priv(priv), flags);
}

static const struct vb2_mem_ops chopin_capture_ops = {
	.alloc = chopin_capture_alloc,
	.put = chopin_capture_put,
	.attach_dmabuf = chopin_capture_attach,
	.detach_dmabuf = chopin_capture_put,
	.map_dmabuf = chopin_capture_map,
	.unmap_dmabuf = chopin_capture_unmap,
	.get_dmabuf = chopin_capture_export,
	.vaddr = chopin_capture_vaddr,
	.cookie = chopin_capture_cookie,
	.mmap = chopin_capture_mmap,
	.prepare = chopin_capture_prepare,
	.finish = chopin_capture_finish,
	.num_users = chopin_capture_users,
};

/* Called under ctx->buf_lock by both regular and input-driven decode. */
void chopin_dpb_hold(struct mtk_video_dec_buf *slot, unsigned int i)
{
	struct vb2_buffer *vb = &slot->vb.vb2_buf;
	struct chopin_capture *plane;

	if (slot->used)
		return;
	if (vb->vb2_queue->mem_ops != &chopin_capture_ops) {
		if (vb->planes[i].dbuf)
			get_dma_buf(vb->planes[i].dbuf);
		return;
	}
	plane = vb->planes[i].mem_priv;
	refcount_inc(&plane->refs);
	slot->dpb[i] = plane;
}

static void chopin_dpb_drop(struct mtk_video_dec_buf *slot)
{
	unsigned int i;

	if (!slot->used)
		return;
	for (i = 0; i < slot->frame_buffer.num_planes; i++) {
		if (slot->dpb[i])
			chopin_capture_put(slot->dpb[i]);
		else if (slot->frame_buffer.fb_base[i].dmabuf)
			dma_buf_put(slot->frame_buffer.fb_base[i].dmabuf);
		slot->dpb[i] = NULL;
		slot->frame_buffer.fb_base[i].dmabuf = NULL;
	}
	slot->used = false;
}
#endif
