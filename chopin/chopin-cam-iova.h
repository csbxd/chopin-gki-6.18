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
	u32 region;
};

/* The seven image client groups are those checked in the merged DT.
 * CCU pseudo ports map to two independent physical port pairs.
 * Never fall back to port 416 for a missing or inactive engine.
 */
static int cam_memory_endpoint(int port)
{
	if (port >= 416 && port <= 424)
		return 0;
	if (port >= 512 && port <= 528)
		return 1;
	if (port >= 576 && port <= 592)
		return 2;
	if (port >= 544 && port <= 560)
		return 3;
	if (port >= 448 && port <= 451)
		return 4;
	if ((port >= 288 && port <= 302) || (port >= 306 && port <= 313))
		return 5;
	if (port >= 352 && port <= 366)
		return 6;
	if (port == 704)
		return 7;
	if (port == 736)
		return 8;
	if (port == 644 || port == 645)
		return 9;
	return -EOPNOTSUPP;
}

/* Release orphaned mappings whose only remaining reference is h->map_list
 * itself (all user fds, ION handles, ISP queues and gralloc clients have
 * already closed them). CCU region mappings are reclaimed only when the
 * caller guarantees CCU is stopped (include_ccu == true).
 */
static u32 cam_heap_reclaim_locked(struct cam_heap *h, bool include_ccu)
{
	u32 i = 0, freed = 0;

	while (i < h->map_count) {
		struct cam_iova_item *item = &h->map_list[i];

		if ((include_ccu || !item->region) && item->buf && item->buf->file &&
		    file_count(item->buf->file) == 1) {
			mdp_unmap_buf(&item->map);
			h->map_bytes -= item->buf->size;
			dma_buf_put(item->buf);
			h->map_count--;
			if (i < h->map_count)
				h->map_list[i] = h->map_list[h->map_count];
			memset(&h->map_list[h->map_count], 0, sizeof(*item));
			freed++;
		} else {
			i++;
		}
	}
	return freed;
}

static u32 cam_heap_reclaim(struct cam_heap *h, bool include_ccu)
{
	guard(mutex)(&h->map_lock);
	return cam_heap_reclaim_locked(h, include_ccu);
}

static int cam_heap_iova(struct cam_heap_client *c, void __user *data)
{
	struct cam_heap *h = c->heap;
	struct cam_iova_request req;
	struct cam_ion_handle *ref;
	struct cam_iova_item *item;
	struct platform_device *client = NULL;
	unsigned int i;
	int rc, index;
	bool ccu;

	if (!h->mdp)
		return -EOPNOTSUPP;
	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	index = cam_memory_endpoint(req.port);
	ccu = index == 7 || index == 8;
	if (req.code != 8 || req.handle < 1 || req.security || req.coherent > ccu) {
		atomic_or((!!req.security) | (!!req.coherent << 1) | ((req.handle < 1) << 2),
			  &h->rejected_flags);
		return -EOPNOTSUPP;
	}
	if (index < 0)
		return index;
	ref = idr_find(&c->handles, req.handle);
	if (!ref)
		return -EINVAL;
	guard(mutex)(&h->map_lock);
	if (!READ_ONCE(h->online) || !h->mdp || !h->mdp->test_ok || !h->mdp->pm_on)
		return -EHOSTDOWN;
	if (ccu && h->mdp->controller_clients)
		client = h->mdp->controller_clients[index == 7];
	else if (index == 9 && h->mdp->post_refs == 7)
		client = h->mdp->post[2];
	else if (index >= 5 && index < 7 && h->mdp->post_refs == 7)
		client = h->mdp->post[index - 5];
	else if (index > 0 && index <= 4 && h->mdp->raw_clients)
		client = h->mdp->raw_clients[index - 1];
	if (index && !client)
		return -EHOSTDOWN;
	for (i = 0; i < h->map_count; i++)
		if (h->map_list[i].buf == ref->buf)
			break;
	if (i < h->map_count && h->map_list[i].region != (ccu ? index : 0))
		return -EXDEV;
	if (i == h->map_count) {
		if (i >= CAM_IOVA_LIMIT || h->map_bytes >= CAM_IOVA_BYTES ||
		    ref->buf->size > CAM_IOVA_BYTES - h->map_bytes) {
			cam_heap_reclaim_locked(h, false);
			i = h->map_count;
		}
		if (i >= CAM_IOVA_LIMIT || h->map_bytes >= CAM_IOVA_BYTES ||
		    ref->buf->size > CAM_IOVA_BYTES - h->map_bytes) {
			h->map_denials++;
			return -ENOMEM;
		}
		item = &h->map_list[i];
		if (ccu) {
			rc = camera_map_for(h->mdp, &client->dev, ref->buf, &item->map,
					    index == 7 ? CCU_CTRL_START : CCU_DDR_START);
			if (rc == -ENOMEM && cam_heap_reclaim_locked(h, true)) {
				i = h->map_count;
				item = &h->map_list[i];
				rc = camera_map_for(h->mdp, &client->dev, ref->buf, &item->map,
						    index == 7 ? CCU_CTRL_START : CCU_DDR_START);
			}
		} else if (client)
			rc = mdp_map_for(h->mdp, &client->dev, ref->buf, &item->map);
		else
			rc = mdp_map_buf(h->mdp, ref->buf, &item->map);
		if (rc)
			return rc;
		get_dma_buf(ref->buf);
		item->buf = ref->buf;
		item->region = ccu ? index : 0;
		h->map_bytes += ref->buf->size;
		h->map_count++;
		if (h->map_bytes > h->peak_bytes)
			h->peak_bytes = h->map_bytes;
		if (h->map_count > h->peak_count)
			h->peak_count = h->map_count;
	}
	req.address = h->map_list[i].map.start;
	req.length = ref->buf->size;
	if (copy_to_user(data, &req, sizeof(req)))
		return -EFAULT;
	atomic_inc(&h->iovas);
	if (ccu)
		atomic_inc(&h->ccu_iovas);
	else if (index >= 5)
		atomic_inc(&h->post_iovas);
	else if (index)
		atomic_inc(&h->raw_iovas);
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
