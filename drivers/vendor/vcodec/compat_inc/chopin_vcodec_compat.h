#ifndef __CHOPIN_VCODEC_COMPAT_H__
#define __CHOPIN_VCODEC_COMPAT_H__

#include <linux/version.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/time.h>
#include <linux/ktime.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/iommu.h>
#include <linux/videodev2.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-dev.h>
#include <media/v4l2-device.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mem2mem.h>
#include <media/videobuf2-v4l2.h>
#include <media/videobuf2-dma-contig.h>

#ifndef VFL_TYPE_GRABBER
#define VFL_TYPE_GRABBER VFL_TYPE_VIDEO
#endif
#ifndef ioremap_nocache
#define ioremap_nocache(a, s) ioremap((a), (s))
#endif

struct chopin_vc_timeval {
	long tv_sec;
	long tv_usec;
};
#define timeval chopin_vc_timeval
static inline void do_gettimeofday(struct chopin_vc_timeval *tv)
{
	struct timespec64 ts;
	ktime_get_real_ts64(&ts);
	tv->tv_sec = (long)ts.tv_sec;
	tv->tv_usec = (long)(ts.tv_nsec / 1000);
}

/* Custom MTK V4L2 FourCCs from stock 4.14 videodev2.h */
#ifndef V4L2_PIX_FMT_ARGB1010102
#define V4L2_PIX_FMT_ARGB1010102	v4l2_fourcc('A', 'B', '3', '0')
#endif
#ifndef V4L2_PIX_FMT_ABGR1010102
#define V4L2_PIX_FMT_ABGR1010102	v4l2_fourcc('A', 'R', '3', '0')
#endif
#ifndef V4L2_PIX_FMT_RGBA1010102
#define V4L2_PIX_FMT_RGBA1010102	v4l2_fourcc('R', 'A', '3', '0')
#endif
#ifndef V4L2_PIX_FMT_BGRA1010102
#define V4L2_PIX_FMT_BGRA1010102	v4l2_fourcc('B', 'A', '3', '0')
#endif
#ifndef V4L2_PIX_FMT_P010M
#define V4L2_PIX_FMT_P010M		v4l2_fourcc('P', '0', '1', '0')
#endif
#ifndef V4L2_PIX_FMT_H265
#define V4L2_PIX_FMT_H265		v4l2_fourcc('H', '2', '6', '5')
#endif
#ifndef V4L2_PIX_FMT_HEIF
#define V4L2_PIX_FMT_HEIF		v4l2_fourcc('H', 'E', 'I', 'F')
#endif
#ifndef V4L2_PIX_FMT_WMV1
#define V4L2_PIX_FMT_WMV1		v4l2_fourcc('W', 'M', 'V', '1')
#endif
#ifndef V4L2_PIX_FMT_WMV2
#define V4L2_PIX_FMT_WMV2		v4l2_fourcc('W', 'M', 'V', '2')
#endif
#ifndef V4L2_PIX_FMT_WMV3
#define V4L2_PIX_FMT_WMV3		v4l2_fourcc('W', 'M', 'V', '3')
#endif
#ifndef V4L2_PIX_FMT_WMVA
#define V4L2_PIX_FMT_WMVA		v4l2_fourcc('W', 'M', 'V', 'A')
#endif
#ifndef V4L2_PIX_FMT_WVC1
#define V4L2_PIX_FMT_WVC1		v4l2_fourcc('W', 'V', 'C', '1')
#endif
#ifndef V4L2_PIX_FMT_MT10S
#define V4L2_PIX_FMT_MT10S		v4l2_fourcc('M', '1', '0', 'S')
#endif
#ifndef V4L2_PIX_FMT_MT10
#define V4L2_PIX_FMT_MT10		v4l2_fourcc('M', 'T', '1', '0')
#endif
#ifndef V4L2_PIX_FMT_P010S
#define V4L2_PIX_FMT_P010S		v4l2_fourcc('P', '0', '1', 'S')
#endif
#ifndef V4L2_PIX_FMT_RGB32_AFBC
#define V4L2_PIX_FMT_RGB32_AFBC		v4l2_fourcc('M', 'C', 'R', '8')
#endif
#ifndef V4L2_PIX_FMT_BGR32_AFBC
#define V4L2_PIX_FMT_BGR32_AFBC		v4l2_fourcc('M', 'C', 'B', '8')
#endif
#ifndef V4L2_PIX_FMT_RGBA1010102_AFBC
#define V4L2_PIX_FMT_RGBA1010102_AFBC	v4l2_fourcc('M', 'C', 'R', 'X')
#endif
#ifndef V4L2_PIX_FMT_BGRA1010102_AFBC
#define V4L2_PIX_FMT_BGRA1010102_AFBC	v4l2_fourcc('M', 'C', 'B', 'X')
#endif
#ifndef V4L2_PIX_FMT_NV12_AFBC
#define V4L2_PIX_FMT_NV12_AFBC		v4l2_fourcc('M', 'C', 'N', '8')
#endif
#ifndef V4L2_PIX_FMT_NV12_10B_AFBC
#define V4L2_PIX_FMT_NV12_10B_AFBC	v4l2_fourcc('M', 'C', 'N', 'X')
#endif

/* Custom MTK V4L2 buffer flags */
#ifndef V4L2_BUF_FLAG_REF_FREED
#define V4L2_BUF_FLAG_REF_FREED			0x00000200
#endif
#ifndef V4L2_BUF_FLAG_NO_CACHE_INVALIDATE
#define V4L2_BUF_FLAG_NO_CACHE_INVALIDATE	0x00000800
#endif
#ifndef V4L2_BUF_FLAG_NO_CACHE_CLEAN
#define V4L2_BUF_FLAG_NO_CACHE_CLEAN		0x00001000
#endif
#ifndef V4L2_BUF_FLAG_CROP_CHANGED
#define V4L2_BUF_FLAG_CROP_CHANGED		0x00008000
#endif
#ifndef V4L2_BUF_FLAG_CSD
#define V4L2_BUF_FLAG_CSD			0x00200000
#endif
#ifndef V4L2_BUF_FLAG_ROI
#define V4L2_BUF_FLAG_ROI			0x00400000
#endif
#ifndef V4L2_BUF_FLAG_HDR_META
#define V4L2_BUF_FLAG_HDR_META			0x00800000
#endif
#ifndef V4L2_BUF_FLAG_QP_META
#define V4L2_BUF_FLAG_QP_META			0x01000000
#endif

/* Custom MTK V4L2 events */
#ifndef V4L2_EVENT_MTK_VCODEC_START
#define V4L2_EVENT_MTK_VCODEC_START	(V4L2_EVENT_PRIVATE_START + 0x00002000)
#define V4L2_EVENT_MTK_VDEC_ERROR	(V4L2_EVENT_MTK_VCODEC_START + 1)
#define V4L2_EVENT_MTK_VDEC_NOHEADER	(V4L2_EVENT_MTK_VCODEC_START + 2)
#define V4L2_EVENT_MTK_VENC_ERROR	(V4L2_EVENT_MTK_VCODEC_START + 3)
#endif

/* Custom MTK V4L2 CIDs */
#ifndef V4L2_CID_MPEG_MTK_BASE
#define V4L2_CID_MPEG_MTK_BASE				(V4L2_CTRL_CLASS_MPEG | 0x2000)
#define V4L2_CID_MPEG_MTK_FRAME_INTERVAL		(V4L2_CID_MPEG_MTK_BASE + 0)
#define V4L2_CID_MPEG_MTK_ERRORMB_MAP			(V4L2_CID_MPEG_MTK_BASE + 1)
#define V4L2_CID_MPEG_MTK_DECODE_MODE			(V4L2_CID_MPEG_MTK_BASE + 2)
#define V4L2_CID_MPEG_MTK_FRAME_SIZE			(V4L2_CID_MPEG_MTK_BASE + 3)
#define V4L2_CID_MPEG_MTK_FIXED_MAX_FRAME_BUFFER	(V4L2_CID_MPEG_MTK_BASE + 4)
#define V4L2_CID_MPEG_MTK_CRC_PATH			(V4L2_CID_MPEG_MTK_BASE + 5)
#define V4L2_CID_MPEG_MTK_GOLDEN_PATH			(V4L2_CID_MPEG_MTK_BASE + 6)
#define V4L2_CID_MPEG_MTK_COLOR_DESC			(V4L2_CID_MPEG_MTK_BASE + 7)
#define V4L2_CID_MPEG_MTK_ASPECT_RATIO			(V4L2_CID_MPEG_MTK_BASE + 8)
#define V4L2_CID_MPEG_MTK_SET_WAIT_KEY_FRAME		(V4L2_CID_MPEG_MTK_BASE + 9)
#define V4L2_CID_MPEG_MTK_SET_NAL_SIZE_LENGTH		(V4L2_CID_MPEG_MTK_BASE + 10)
#define V4L2_CID_MPEG_MTK_SEC_DECODE			(V4L2_CID_MPEG_MTK_BASE + 11)
#define V4L2_CID_MPEG_MTK_FIX_BUFFERS			(V4L2_CID_MPEG_MTK_BASE + 12)
#define V4L2_CID_MPEG_MTK_FIX_BUFFERS_SVP		(V4L2_CID_MPEG_MTK_BASE + 13)
#define V4L2_CID_MPEG_MTK_INTERLACING			(V4L2_CID_MPEG_MTK_BASE + 14)
#define V4L2_CID_MPEG_MTK_CODEC_TYPE			(V4L2_CID_MPEG_MTK_BASE + 15)
#define V4L2_CID_MPEG_MTK_OPERATING_RATE		(V4L2_CID_MPEG_MTK_BASE + 16)
#define V4L2_CID_MPEG_MTK_SEC_ENCODE			(V4L2_CID_MPEG_MTK_BASE + 17)
#define V4L2_CID_MPEG_MTK_QUEUED_FRAMEBUF_COUNT		(V4L2_CID_MPEG_MTK_BASE + 18)
#define V4L2_CID_MPEG_MTK_UFO_MODE			(V4L2_CID_MPEG_MTK_BASE + 19)
#define V4L2_CID_MPEG_MTK_ENCODE_SCENARIO		(V4L2_CID_MPEG_MTK_BASE + 20)
#define V4L2_CID_MPEG_MTK_ENCODE_NONREFP		(V4L2_CID_MPEG_MTK_BASE + 21)
#define V4L2_CID_MPEG_MTK_ENCODE_DETECTED_FRAMERATE	(V4L2_CID_MPEG_MTK_BASE + 22)
#define V4L2_CID_MPEG_MTK_ENCODE_RFS_ON			(V4L2_CID_MPEG_MTK_BASE + 23)
#define V4L2_CID_MPEG_MTK_ENCODE_OPERATION_RATE		(V4L2_CID_MPEG_MTK_BASE + 24)
#define V4L2_CID_MPEG_MTK_ENCODE_ROI_RC_QP		(V4L2_CID_MPEG_MTK_BASE + 25)
#define V4L2_CID_MPEG_MTK_ENCODE_ROI_ON			(V4L2_CID_MPEG_MTK_BASE + 26)
#define V4L2_CID_MPEG_MTK_ENCODE_GRID_SIZE		(V4L2_CID_MPEG_MTK_BASE + 27)
#define V4L2_CID_MPEG_MTK_RESOLUTION_CHANGE		(V4L2_CID_MPEG_MTK_BASE + 28)
#define V4L2_CID_MPEG_MTK_MAX_WIDTH			(V4L2_CID_MPEG_MTK_BASE + 29)
#define V4L2_CID_MPEG_MTK_MAX_HEIGHT			(V4L2_CID_MPEG_MTK_BASE + 30)
#define V4L2_CID_MPEG_MTK_ENCODE_RC_I_FRAME_QP		(V4L2_CID_MPEG_MTK_BASE + 31)
#define V4L2_CID_MPEG_MTK_ENCODE_RC_P_FRAME_QP		(V4L2_CID_MPEG_MTK_BASE + 32)
#define V4L2_CID_MPEG_MTK_ENCODE_RC_B_FRAME_QP		(V4L2_CID_MPEG_MTK_BASE + 33)
#define V4L2_CID_MPEG_VIDEO_ENABLE_TSVC			(V4L2_CID_MPEG_MTK_BASE + 34)
#define V4L2_CID_MPEG_MTK_ENCODE_NONREFP_FREQ		(V4L2_CID_MPEG_MTK_BASE + 35)
#define V4L2_CID_MPEG_MTK_ENCODE_RC_MAX_QP		(V4L2_CID_MPEG_MTK_BASE + 36)
#define V4L2_CID_MPEG_MTK_ENCODE_RC_MIN_QP		(V4L2_CID_MPEG_MTK_BASE + 37)
#define V4L2_CID_MPEG_MTK_ENCODE_RC_I_P_QP_DELTA	(V4L2_CID_MPEG_MTK_BASE + 38)
#define V4L2_CID_MPEG_MTK_ENCODE_RC_QP_CONTROL_MODE	(V4L2_CID_MPEG_MTK_BASE + 39)
enum v4l2_mpeg_video_qp_control_mode {
	V4L2_MPEG_VIDEO_QP_CONTROL_MODE_DEF   = 0,
	V4L2_MPEG_VIDEO_QP_CONTROL_MODE_FRAME = 1,
	V4L2_MPEG_VIDEO_QP_CONTROL_MODE_MB    = 2,
};
#define V4L2_CID_MPEG_MTK_ENCODE_RC_FRAME_LEVEL_QP	(V4L2_CID_MPEG_MTK_BASE + 40)
#define V4L2_CID_MPEG_MTK_ENCODE_MAX_REFP_NUM		(V4L2_CID_MPEG_MTK_BASE + 41)
#define V4L2_CID_MPEG_MTK_ENCODE_REFP_DISTANCE		(V4L2_CID_MPEG_MTK_BASE + 42)
#define V4L2_CID_MPEG_MTK_ENCODE_REFP_MAX_FRAME_NUM	(V4L2_CID_MPEG_MTK_BASE + 43)
#define V4L2_CID_MPEG_MTK_ENCODE_REFP_FRAME_NUM		(V4L2_CID_MPEG_MTK_BASE + 44)
#define V4L2_CID_MPEG_MTK_LOG				(V4L2_CID_MPEG_MTK_BASE + 46)
#define V4L2_CID_MPEG_MTK_ENCODE_ENABLE_DUMMY_NAL	(V4L2_CID_MPEG_MTK_BASE + 47)
#endif

/*
 * Stock v4l2_ctrl_fill() supplied names and types for the MTK IDs.
 * GKI has no such entries and rejects unnamed controls with -ERANGE.
 */
static inline void chopin_vcodec_ctrl(struct v4l2_ctrl_handler *hdl,
		const struct v4l2_ctrl_ops *ops, u32 id, const char *name,
		enum v4l2_ctrl_type type, u32 flags, s32 min, s32 max, s32 def)
{
	const struct v4l2_ctrl_config cfg = {
		.ops = ops, .id = id, .name = name, .type = type,
		.flags = flags, .min = min, .max = max, .step = 1, .def = def,
	};

	v4l2_ctrl_new_custom(hdl, &cfg, NULL);
}

/* CONFIG_MTK_IOMMU_V2 was a 4.14 vendor symbol. The ACK DMA domain
 * itself describes the upper IOVA bits used by the VCU ABI.
 */
static inline int chopin_vcodec_dma_setup(struct device *dev,
					 struct iommu_domain **domain)
{
	struct iommu_domain *d = iommu_get_domain_for_dev(dev);
	int ret;

	*domain = NULL;
	if (!d) {
		dev_warn(dev, "no codec M4U domain, capability queries only\n");
		return 0;
	}
	if (!iommu_is_dma_domain(d) || !d->geometry.force_aperture ||
	    d->geometry.aperture_start != SZ_4G ||
	    d->geometry.aperture_end != 2 * SZ_4G - SZ_8M - 1)
		return dev_err_probe(dev, -ERANGE, "expected codec M4U region 1\n");

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(34));
	if (ret)
		return ret;
	dma_set_max_seg_size(dev, SZ_128M);
	*domain = d;
	return 0;
}

/* Camera codec preparation and transition serialization are provided by
 * the shared Chopin bus module.
 */
#include <linux/chopin_bus.h>

static inline int chopin_codec_prepare_mm(void)
{
	return chopin_bus_cam_prepare_codec();
}

int chopin_codec_link_larb(struct device *dev, u32 id);
int chopin_codec_dma_get(struct device *dev);
void chopin_codec_dma_put(struct device *dev);
int chopin_codec_prepare_streaming(struct vb2_queue *q);
void chopin_codec_unprepare_streaming(struct vb2_queue *q);

/* Sideband buffers are not queued through vb2. Retain their mappings
 * until buffer completion, since unmap invalidates the ACK IOVA.
 */
int chopin_general_mmap(void *ctx, dma_addr_t iova, struct vm_area_struct *vma);

struct chopin_sideband {
	struct dma_buf_attachment *attachment;
	struct sg_table *sgt;
};

static inline void chopin_sideband_put(struct chopin_sideband *map)
{
	struct dma_buf_attachment *a = map->attachment;
	struct dma_buf *buf;

	if (!a)
		return;
	buf = a->dmabuf;
	dma_buf_unmap_attachment_unlocked(a, map->sgt, DMA_BIDIRECTIONAL);
	dma_buf_detach(buf, a);
	dma_buf_put(buf);
	map->attachment = NULL;
	map->sgt = NULL;
}

static inline int chopin_sideband_get(struct chopin_sideband *map,
				      struct device *dev, int fd)
{
	struct dma_buf_attachment *a;
	struct dma_buf *buf;
	struct sg_table *sgt;

	if (map->attachment)
		return -EBUSY;
	buf = dma_buf_get(fd);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	a = dma_buf_attach(buf, dev);
	if (IS_ERR(a)) {
		dma_buf_put(buf);
		return PTR_ERR(a);
	}
	sgt = dma_buf_map_attachment_unlocked(a, DMA_BIDIRECTIONAL);
	if (IS_ERR(sgt)) {
		dma_buf_detach(buf, a);
		dma_buf_put(buf);
		return PTR_ERR(sgt);
	}
	map->attachment = a;
	map->sgt = sgt;
	if (!sgt->nents || sg_dma_len(sgt->sgl) < buf->size) {
		chopin_sideband_put(map);
		return -ERANGE;
	}
	return 0;
}

/* Use standard 6.18 vb2_dma_contig_memops */
#define mtk_dma_contig_memops vb2_dma_contig_memops

/* SMI / MTCMOS power domain controls implemented in chopin_vcodec_pwr.c */
#define SMI_LARB4 4
#define SMI_LARB5 5
#define SMI_LARB7 7
#define SMI_LARB8 8
int chopin_vcodec_smi_enable(int larb_id, const char *user);
int chopin_vcodec_smi_disable(int larb_id, const char *user);
#define smi_bus_prepare_enable(larb, name) chopin_vcodec_smi_enable((larb), (name))
#define smi_bus_disable_unprepare(larb, name) chopin_vcodec_smi_disable((larb), (name))

/* AEE / CMDQ-util / MMProfile stubs */
#define aee_kernel_exception_api(file, line, opt, mod, fmt, ...) pr_err("vcodec_aee: " fmt, ##__VA_ARGS__)
#define aee_kernel_warning_api(file, line, opt, mod, fmt, ...) pr_warn("vcodec_aee: " fmt, ##__VA_ARGS__)
#define DB_OPT_DEFAULT 0
#define DB_OPT_FTRACE 0
static inline void mmprofile_log_ex(u32 e, u32 t, u32 d1, u32 d2) { }
static inline int cmdq_util_init(void) { return 0; }
static inline void cmdq_util_track(void *pkt) { }
static inline void cmdq_util_err_enable(void) { }
static inline void cmdq_util_err_disable(void) { }
static inline void cmdq_util_dump_dbg_reg(void *chan) { }
static inline bool cmdq_util_is_feature_en(u8 feature) { return false; }
static inline u32 cmdq_util_get_bit_feature(void) { return 0; }
static inline void cmdq_util_msg(const char *fmt, ...) { }
static inline void cmdq_util_err(const char *fmt, ...) { }
#define cmdq_util_log(fmt, ...) do { } while (0)
#define cmdq_util_error_save(fmt, ...) do { } while (0)


#include <linux/timer.h>
#include <linux/pm_wakeup.h>
#ifndef from_timer
#define from_timer(var, callback_timer, timer_fieldname) timer_container_of(var, callback_timer, timer_fieldname)
#endif
#ifndef del_timer
#define del_timer(t) timer_delete(t)
#endif
#ifndef del_timer_sync
#define del_timer_sync(t) timer_delete_sync(t)
#endif


static inline void chopin_dcache_civac(void *addr, size_t len)
{
	unsigned long start = (unsigned long)addr & ~63UL;
	unsigned long end = (unsigned long)addr + len;
	while (start < end) {
		asm volatile("dc civac, %0" : : "r"(start) : "memory");
		start += 64;
	}
	asm volatile("dsb sy" : : : "memory");
}
#define __dma_map_area(addr, size, dir) chopin_dcache_civac((void *)(addr), (size))
#define __dma_unmap_area(addr, size, dir) chopin_dcache_civac((void *)(addr), (size))
#define dmac_map_area(addr, size, dir) chopin_dcache_civac((void *)(addr), (size))
#define dmac_unmap_area(addr, size, dir) chopin_dcache_civac((void *)(addr), (size))
void *cmdq_mbox_buf_alloc(struct device *dev, dma_addr_t *pa_out);
void cmdq_mbox_buf_free(struct device *dev, void *va, dma_addr_t pa);


#ifndef V4L2_CTRL_CLASS_MPEG
#define V4L2_CTRL_CLASS_MPEG V4L2_CTRL_CLASS_CODEC
#endif

static inline struct vb2_buffer *chopin_m2m_next_src(struct v4l2_m2m_ctx *m2m_ctx)
{
	struct vb2_v4l2_buffer *b = v4l2_m2m_next_src_buf(m2m_ctx);
	return b ? &b->vb2_buf : NULL;
}
static inline struct vb2_buffer *chopin_m2m_next_dst(struct v4l2_m2m_ctx *m2m_ctx)
{
	struct vb2_v4l2_buffer *b = v4l2_m2m_next_dst_buf(m2m_ctx);
	return b ? &b->vb2_buf : NULL;
}
static inline struct vb2_buffer *chopin_m2m_remove_src(struct v4l2_m2m_ctx *m2m_ctx)
{
	struct vb2_v4l2_buffer *b = v4l2_m2m_src_buf_remove(m2m_ctx);
	return b ? &b->vb2_buf : NULL;
}
static inline struct vb2_buffer *chopin_m2m_remove_dst(struct v4l2_m2m_ctx *m2m_ctx)
{
	struct vb2_v4l2_buffer *b = v4l2_m2m_dst_buf_remove(m2m_ctx);
	return b ? &b->vb2_buf : NULL;
}
#define v4l2_m2m_next_src_buf(c) chopin_m2m_next_src(c)
#define v4l2_m2m_next_dst_buf(c) chopin_m2m_next_dst(c)
#define v4l2_m2m_src_buf_remove(c) chopin_m2m_remove_src(c)
#define v4l2_m2m_dst_buf_remove(c) chopin_m2m_remove_dst(c)


#ifndef V4L2_PIX_FMT_AV1
#define V4L2_PIX_FMT_AV1 v4l2_fourcc('A', 'V', '0', '1')
#endif
#ifndef strlcpy
#define strlcpy strscpy
#endif
static inline u64 chopin_v4l2_tv_to_ns(const struct __kernel_v4l2_timeval *tv)
{
	return (u64)tv->tv_sec * NSEC_PER_SEC + (u64)tv->tv_usec * NSEC_PER_USEC;
}
#define timeval_to_ns(tv) chopin_v4l2_tv_to_ns((const struct __kernel_v4l2_timeval *)(tv))


static inline int smi_debug_bus_hang_detect(bool dump, const char *user) { return 0; }
#endif
