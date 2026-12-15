/* SPDX-License-Identifier: GPL-2.0-only */
/* Camera HAL mappings have session lifetime. An fd can be re-imported
 * through another legacy handle. Pin one attachment per DMA-BUF and
 * return it only after the camera client and receiver have stopped.
 */
#ifndef CHOPIN_CAM_IOVA_H
#define CHOPIN_CAM_IOVA_H
struct cam_iova_request {
	u32 code, pad;
	s32 handle;
	u32 reserved;
	s32 port;
	u32 security, coherent, lower, upper, pad2;
	u64 address, length;
};

struct cam_iova_item {
	struct dma_buf *buf;
	struct camera_mapping map;
};

static int cam_heap_iova(struct cam_heap_client *c, void __user *data)
{
	struct cam_heap *h = c->heap;
	struct cam_iova_request req;
	struct cam_ion_handle *ref;
	struct cam_iova_item *item;
	unsigned int i;
	int rc;

	if (!h->mdp)
		return -EOPNOTSUPP;
	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	if (req.code != 8 || req.handle < 1 || req.port != 416 || req.security || req.coherent)
		return -EOPNOTSUPP;
	ref = idr_find(&c->handles, req.handle);
	if (!ref)
		return -EINVAL;
	guard(mutex)(&h->map_lock);
	if (!READ_ONCE(h->online) || !h->mdp || !h->mdp->test_ok || !h->mdp->pm_on)
		return -EHOSTDOWN;
	for (i = 0; i < h->map_count; i++)
		if (h->map_list[i].buf == ref->buf)
			break;
	if (i == h->map_count) {
		if (i >= CAM_IOVA_LIMIT || ref->buf->size > SZ_128M - h->map_bytes)
			return -ENOMEM;
		item = &h->map_list[i];
		rc = mdp_map_buf(h->mdp, ref->buf, &item->map);
		if (rc)
			return rc;
		get_dma_buf(ref->buf);
		item->buf = ref->buf;
		h->map_bytes += ref->buf->size;
		h->map_count++;
	}
	req.address = h->map_list[i].map.start;
	req.length = ref->buf->size;
	if (copy_to_user(data, &req, sizeof(req)))
		return -EFAULT;
	atomic_inc(&h->iovas);
	return 0;
}

static void cam_heap_unmap(struct cam_heap *h)
{
	guard(mutex)(&h->map_lock);
	while (h->map_count) {
		struct cam_iova_item *item = &h->map_list[--h->map_count];

		mdp_unmap_buf(&item->map);
		h->map_bytes -= item->buf->size;
		dma_buf_put(item->buf);
		item->buf = NULL;
	}
	h->mdp = NULL;
}
#endif
