/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_VDEC_DPB_H
#define CHOPIN_VDEC_DPB_H
#include <linux/refcount.h>
#include <media/videobuf2-dma-sg.h>

/* MT6893 can display a CAPTURE frame before the decoder releases its
 * reference. 4.14 ION kept the IOVA valid for the life of the backing
 * buffer. Here the IOVA belongs to the specific vb2 attachment.
 * Keep that exact mapping, including its cookie and vmap, until both
 * vb2 and the hardware DPB have dropped it. No session-wide frame cache.
 */
struct chopin_capture {
	struct dma_buf *dbuf;
	void *mem;
	struct vb2_buffer *vb;
	unsigned long size;
	struct sg_table *sgt;
	dma_addr_t addr;
	refcount_t refs;
};

static void *chopin_capture_new(void *mem, struct dma_buf *dbuf,
				struct vb2_buffer *vb, unsigned long size)
{
	struct chopin_capture *plane;

	if (IS_ERR_OR_NULL(mem))
		return mem;
	plane = kzalloc(sizeof(*plane), GFP_KERNEL);
	if (!plane) {
		if (dbuf)
			vb2_dma_sg_memops.detach_dmabuf(mem);
		else
			vb2_dma_contig_memops.put(mem);
		return ERR_PTR(-ENOMEM);
	}
	plane->mem = mem;
	plane->vb = vb;
	plane->size = size;
	plane->dbuf = dbuf;
	if (dbuf)
		get_dma_buf(dbuf);
	refcount_set(&plane->refs, 1);
	return plane;
}

static void *chopin_capture_alloc(struct vb2_buffer *vb, struct device *dev,
				   unsigned long size)
{
	return chopin_capture_new(vb2_dma_contig_memops.alloc(vb, dev, size), NULL, vb, size);
}

static void *chopin_capture_attach(struct vb2_buffer *vb, struct device *dev,
				    struct dma_buf *dbuf, unsigned long size)
{
	return chopin_capture_new(vb2_dma_sg_memops.attach_dmabuf(vb, dev, dbuf, size),
				  dbuf, vb, size);
}

/* vb2-dc exposes only the IOVA. Import through vb2-sg so we can sync
 * that same mapping, retaining vb2-dc's contiguous DMA prefix requirement.
 * A single IOVA range need not be a single physical segment.
 */
static bool chopin_capture_contiguous(struct sg_table *sgt, unsigned long size)
{
	struct scatterlist *sg;
	dma_addr_t next;
	unsigned int i;

	if (!sgt || !sgt->sgl || !sgt->nents)
		return false;
	next = sg_dma_address(sgt->sgl);
	for_each_sgtable_dma_sg(sgt, sg, i) {
		if (sg_dma_address(sg) != next)
			return false;
		if (sg_dma_len(sg) >= size)
			return true;
		size -= sg_dma_len(sg);
		next += sg_dma_len(sg);
	}
	return false;
}

static int chopin_capture_map(void *priv)
{
	struct chopin_capture *plane = priv;
	struct sg_table *sgt;
	int rc;

	if (plane->sgt)
		return 0;
	rc = vb2_dma_sg_memops.map_dmabuf(plane->mem);
	if (rc)
		return rc;
	sgt = vb2_dma_sg_memops.cookie(plane->vb, plane->mem);
	if (!chopin_capture_contiguous(sgt, plane->size)) {
		vb2_dma_sg_memops.unmap_dmabuf(plane->mem);
		return -EFAULT;
	}
	plane->addr = sg_dma_address(sgt->sgl);
	plane->sgt = sgt;
	return 0;
}

static void chopin_capture_unmap(void *priv)
{
	struct chopin_capture *plane = priv;

	/* vb2 calls unmap immediately before detach. A concurrent DPB
	 * release cannot free the object while vb2 still owns its ref.
	 */
	if (plane->sgt && refcount_read(&plane->refs) == 1) {
		vb2_dma_sg_memops.unmap_dmabuf(plane->mem);
		plane->sgt = NULL;
	}
}

static void chopin_capture_put(void *priv)
{
	struct chopin_capture *plane = priv;

	if (!refcount_dec_and_test(&plane->refs))
		return;
	if (plane->dbuf) {
		if (plane->sgt)
			vb2_dma_sg_memops.unmap_dmabuf(plane->mem);
		vb2_dma_sg_memops.detach_dmabuf(plane->mem);
		dma_buf_put(plane->dbuf);
	} else {
		vb2_dma_contig_memops.put(plane->mem);
	}
	kfree(plane);
}

static void *chopin_capture_cookie(struct vb2_buffer *vb, void *priv)
{
	struct chopin_capture *plane = priv;

	if (plane->dbuf)
		return &plane->addr;
	return vb2_dma_contig_memops.cookie(vb, plane->mem);
}

static void *chopin_capture_vaddr(struct vb2_buffer *vb, void *priv)
{
	struct chopin_capture *plane = priv;

	if (plane->dbuf)
		return vb2_dma_sg_memops.vaddr(vb, plane->mem);
	return vb2_dma_contig_memops.vaddr(vb, plane->mem);
}

/* Imported buffers are explicitly synchronized in the decoder's queue
 * callbacks, which have the V4L2 cache hints and secure-session state.
 */
static void chopin_capture_prepare(void *priv)
{
	struct chopin_capture *plane = priv;

	if (!plane->dbuf)
		vb2_dma_contig_memops.prepare(plane->mem);
}

static void chopin_capture_finish(void *priv)
{
	struct chopin_capture *plane = priv;

	if (!plane->dbuf)
		vb2_dma_contig_memops.finish(plane->mem);
}

static unsigned int chopin_capture_users(void *priv)
{
	struct chopin_capture *plane = priv;

	if (plane->dbuf)
		return vb2_dma_sg_memops.num_users(plane->mem);
	return vb2_dma_contig_memops.num_users(plane->mem);
}

static int chopin_capture_mmap(void *priv, struct vm_area_struct *vma)
{
	struct chopin_capture *plane = priv;

	return vb2_dma_contig_memops.mmap(plane->mem, vma);
}

static struct dma_buf *chopin_capture_export(struct vb2_buffer *vb, void *priv,
					      unsigned long flags)
{
	struct chopin_capture *plane = priv;

	return vb2_dma_contig_memops.get_dmabuf(vb, plane->mem, flags);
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
