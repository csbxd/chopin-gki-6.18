/* SPDX-License-Identifier: GPL-2.0-only */
/* Camera HAL mappings have session lifetime. An fd can be re-imported
 * through another legacy handle. Pin one attachment per DMA-BUF and
 * return it only after the camera client and receiver have stopped.
 */
#ifndef CHOPIN_CAM_IOVA_H
#define CHOPIN_CAM_IOVA_H
#include <linux/security.h>

/* Only the three graphics domains on K10A use the display-side DpDriver.
 * UID 1000 alone would include unrelated framework and system apps.
 */
static u32 mdp_display_sid(void)
{
	struct lsm_context ctx = {};
	u32 sid = 0;
	bool allowed;

	if (!uid_eq(current_euid(), KUIDT_INIT(1000)))
		return 0;
	security_cred_getsecid(current_cred(), &sid);
	if (!sid || security_secid_to_secctx(sid, &ctx) < 0)
		return 0;
	allowed = ctx.context && (!strcmp(ctx.context, "u:r:surfaceflinger:s0") ||
				  !strcmp(ctx.context, "u:r:hal_graphics_composer_default:s0") ||
				  !strcmp(ctx.context, "u:r:mtk_hal_mms:s0"));
	security_release_secctx(&ctx);
	return allowed ? sid : 0;
}

struct cam_iova_request {
	u32 code, pad;
	s32 handle;
	u32 reserved;
	s32 port;
	u32 security, coherent, lower, upper, pad2;
	u64 address, length;
};

struct compat_cam_iova_request {
	u32 code, pad;
	s32 handle;
	u32 port;
	u32 security, coherent, lower, upper;
	u64 address;
	u32 length, pad2;
};
static_assert(offsetof(struct compat_cam_iova_request, handle) == 8);
static_assert(offsetof(struct compat_cam_iova_request, port) == 12);
static_assert(offsetof(struct compat_cam_iova_request, security) == 16);
static_assert(offsetof(struct compat_cam_iova_request, coherent) == 20);
static_assert(offsetof(struct compat_cam_iova_request, lower) == 24);
static_assert(offsetof(struct compat_cam_iova_request, upper) == 28);
static_assert(offsetof(struct compat_cam_iova_request, address) == 32);
static_assert(offsetof(struct compat_cam_iova_request, length) == 40);
static_assert(sizeof(struct compat_cam_iova_request) == 48);

static bool vcodec_uid(void)
{
	return uid_eq(current_euid(), KUIDT_INIT(1013)) ||
	       uid_eq(current_euid(), KUIDT_INIT(1046));
}

static bool vcodec_port_allowed(int port)
{
	return port == 0 || port == 64 || port == 66 || (port >= 128 && port <= 191) || (port >= 224 && port <= 287);
}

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

/* The video LARBs select bank 1. A bank-2 camera address truncated by
 * the 32-bit firmware would point at unrelated memory. Pin the VCU
 * attachment with the ION handle and keep it out of camera teardown.
 */
static int codec_handle_map(struct cam_ion_handle *ref, bool post)
{
	struct device_node *np;
	struct platform_device *vcu;
	struct iommu_domain *domain;
	struct dma_buf_attachment *a;
	struct sg_table *sgt;
	struct scatterlist *sg;
	struct camera_mapping *map = post ? &ref->post : &ref->codec;
	u64 start = post ? CAM_DMA_START : SZ_4G;
	u64 limit = start + SZ_4G - SZ_8M;
	size_t pos = 0;
	unsigned int i;
	int ret = -EXDEV;

	if (map->attachment)
		return 0;
	/* DpIonHandler configures RDMA0 and WROT0 for MDP in region 2.
	 * VDEC/VENC still use region 1 even for the same imported fd.
	 */
	np = of_find_node_by_path(post ? "/chopin-camera-id/mdp-even-dma" : "/vcu@16000000");
	if (!np)
		return -ENODEV;
	vcu = of_find_device_by_node(np);
	of_node_put(np);
	if (!vcu)
		return -ENODEV;
	domain = iommu_get_domain_for_dev(&vcu->dev);
	if (!domain || !iommu_is_dma_domain(domain) || !domain->geometry.force_aperture ||
	    domain->geometry.aperture_start != start ||
	    domain->geometry.aperture_end != limit - 1)
		goto put;
	a = dma_buf_attach(ref->buf, &vcu->dev);
	if (IS_ERR(a)) {
		ret = PTR_ERR(a);
		goto put;
	}
	sgt = dma_buf_map_attachment_unlocked(a, DMA_BIDIRECTIONAL);
	if (IS_ERR(sgt)) {
		ret = PTR_ERR(sgt);
		dma_buf_detach(ref->buf, a);
		goto put;
	}
	map->attachment = a;
	map->sgt = sgt;
	ret = -ERANGE;
	if (!sgt->nents || !sgt->sgl)
		goto unmap;
	map->start = sg_dma_address(sgt->sgl);
	if (ref->buf->size > limit - start || map->start < start ||
	    map->start > limit - ref->buf->size ||
	    (post && !mdp_iova_ok(map->start, ref->buf->size)))
		goto unmap;
	for_each_sgtable_dma_sg(sgt, sg, i) {
		if (sg_dma_address(sg) != map->start + pos ||
		    sg_dma_len(sg) > ref->buf->size - pos)
			goto unmap;
		pos += sg_dma_len(sg);
	}
	if (pos == ref->buf->size)
		return 0;
unmap:
	mdp_unmap_buf(map);
put:
	put_device(&vcu->dev);
	return ret;
}

static int cam_heap_iova_core(struct cam_heap_client *c, struct cam_iova_request *req)
{
	struct cam_heap *h = c->heap;
	struct cam_ion_handle *ref;
	struct cam_iova_item *item;
	struct platform_device *client = NULL;
	unsigned int i;
	int rc, index;
	bool ccu, vcodec;
	bool display = !!mdp_display_sid();

	if (display) {
		/* Only the four RDMA/WROT ports of mdp-even-dma. No VCU,
		 * CCU or global camera mapping is exposed to this client.
		 */
		if (req->port < 64 || req->port > 67) {
			pr_warn_ratelimited("chopin-ion: display rejected port=%d\n", req->port);
			return -EOPNOTSUPP;
		}
		vcodec = true;
		index = 0;
	} else if (vcodec_uid()) {
		if (!vcodec_port_allowed(req->port)) {
			pr_warn_ratelimited("chopin-ion: vcodec rejected port=%d\n", req->port);
			return -EOPNOTSUPP;
		}
		vcodec = true;
		index = 0;
	} else {
		vcodec = false;
		index = cam_memory_endpoint(req->port);
	}
	ccu = !vcodec && (index == 7 || index == 8);
	if (req->code != 8 || req->handle < 1 || req->security || req->coherent > ccu) {
		atomic_or((!!req->security) | (!!req->coherent << 1) | ((req->handle < 1) << 2),
			  &h->rejected_flags);
		return -EOPNOTSUPP;
	}
	if (index < 0)
		return index;
	ref = idr_find(&c->handles, req->handle);
	if (!ref)
		return -EINVAL;
	if (vcodec) {
		bool post = display || req->port == 64 || req->port == 66;

		rc = codec_handle_map(ref, post);
		if (rc)
			return rc;
		req->address = post ? ref->post.start : ref->codec.start;
		req->length = ref->buf->size;
		atomic_inc(&h->iovas);
		return 0;
	}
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
	req->address = h->map_list[i].map.start;
	req->length = ref->buf->size;
	atomic_inc(&h->iovas);
	if (ccu)
		atomic_inc(&h->ccu_iovas);
	else if (index >= 5)
		atomic_inc(&h->post_iovas);
	else if (index)
		atomic_inc(&h->raw_iovas);
	return 0;
}

static int cam_heap_iova(struct cam_heap_client *c, void __user *data)
{
	struct cam_iova_request req;
	int rc;

	if (copy_from_user(&req, data, sizeof(req)))
		return -EFAULT;
	rc = cam_heap_iova_core(c, &req);
	if (rc)
		return rc;
	if (copy_to_user(data, &req, sizeof(req)))
		return -EFAULT;
	return 0;
}

#ifdef CONFIG_COMPAT
static int cam_heap_compat_iova(struct cam_heap_client *c, void __user *data)
{
	struct compat_cam_iova_request creq;
	struct cam_iova_request req = {};
	int rc;

	if (copy_from_user(&creq, data, sizeof(creq)))
		return -EFAULT;
	req.code = creq.code;
	req.handle = creq.handle;
	req.port = (s32)creq.port;
	req.security = creq.security;
	req.coherent = creq.coherent;
	req.lower = creq.lower;
	req.upper = creq.upper;
	rc = cam_heap_iova_core(c, &req);
	if (rc)
		return rc;
	creq.address = req.address;
	creq.length = (u32)req.length;
	if (copy_to_user(data, &creq, sizeof(creq)))
		return -EFAULT;
	return 0;
}
#endif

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
