/*
 * Copyright (c) 2016 MediaTek Inc.
 * Author: Daniel Hsiao <daniel.hsiao@mediatek.com>
 *      Jungchang Tsao <jungchang.tsao@mediatek.com>
 *      Tiffany Lin <tiffany.lin@mediatek.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/slab.h>

#include "venc_drv_base.h"
#include "venc_drv_if.h"

#include "mtk_vcodec_enc.h"
#include "mtk_vcodec_enc_pm.h"

#ifdef CONFIG_VIDEO_MEDIATEK_VCU
#include "mtk_vcu.h"
const struct venc_common_if *get_enc_common_if(void);
const struct venc_common_if *get_enc_log_if(void);
#endif

#ifdef CONFIG_VIDEO_MEDIATEK_VPU
#include "mtk_vpu.h"
const struct venc_common_if *get_h264_enc_comm_if(void);
const struct venc_common_if *get_vp8_enc_comm_if(void);
#endif

int venc_if_init(struct mtk_vcodec_ctx *ctx, unsigned int fourcc)
{
	int ret = 0;

	ctx->oal_vcodec = 0;
	mtk_venc_init_ctx_pm(ctx);

#ifdef CONFIG_VIDEO_MEDIATEK_VCU
	switch (fourcc) {
	case V4L2_PIX_FMT_H264:
	case V4L2_PIX_FMT_H265:
	case V4L2_PIX_FMT_HEIF:
	case V4L2_PIX_FMT_MPEG4:
	case V4L2_PIX_FMT_H263:
		ctx->enc_if = get_enc_common_if();
		ctx->oal_vcodec = 0;
		break;
	case V4L2_CID_MPEG_MTK_LOG:
		ctx->enc_if = get_enc_log_if();
		return 0;
	default:
		return -EINVAL;
	}
#endif
#ifdef CONFIG_VIDEO_MEDIATEK_VPU
	switch (fourcc) {
	case V4L2_PIX_FMT_VP8:
		ctx->enc_if = get_vp8_enc_comm_if();
		break;
	case V4L2_PIX_FMT_H264:
		ctx->enc_if = get_h264_enc_comm_if();
		break;
	default:
		return -EINVAL;
	}
#endif
	ret = ctx->enc_if->init(ctx, (unsigned long *)&ctx->drv_handle);

	return ret;
}

int venc_if_get_param(struct mtk_vcodec_ctx *ctx, enum venc_get_param_type type,
					  void *out)
{
	struct venc_inst *inst = NULL;
	int ret = 0;
	int drv_handle_exist = 1;

	if (!ctx->drv_handle) {
		inst = kzalloc(sizeof(struct venc_inst), GFP_KERNEL);
		if (!inst)
			return -ENOMEM;
		inst->ctx = ctx;
		ctx->drv_handle = (unsigned long)(inst);
		ctx->enc_if = get_enc_common_if();
		drv_handle_exist = 0;
		mtk_v4l2_debug(0, "%s init drv_handle = 0x%lx",
			__func__, ctx->drv_handle);
	}

	ret = ctx->enc_if->get_param(ctx->drv_handle, type, out);

	if (!drv_handle_exist) {
		kfree(inst);
		ctx->drv_handle = 0;
		ctx->enc_if = NULL;
	}

	return ret;
}

int venc_if_set_param(struct mtk_vcodec_ctx *ctx,
	enum venc_set_param_type type, struct venc_enc_param *in)
{
	int ret = 0;

	ret = ctx->enc_if->set_param(ctx->drv_handle, type, in);

	return ret;
}

/* One VENC device. VCU serializes these hooks with its GCE mutex.
 * A batch may outlive its first context and finish on a different one.
 */
static unsigned int gce_pending[MTK_VENC_HW_NUM];

int venc_encode_prepare(void *ctx_prepare,
	unsigned int core_id, unsigned long *flags)
{
	struct mtk_vcodec_ctx *ctx = (struct mtk_vcodec_ctx *)ctx_prepare;
	int ret;

	if (ctx == NULL || core_id >= MTK_VENC_HW_NUM)
		return -EINVAL;

	if (ctx->dev->curr_enc_ctx[core_id])
		return -EBUSY;

	ret = chopin_codec_dma_get(&ctx->dev->plat_dev->dev);
	if (ret)
		return ret;
	ret = mtk_vcodec_enc_clock_on(ctx, core_id);
	if (ret) {
		chopin_codec_dma_put(&ctx->dev->plat_dev->dev);
		return ret;
	}
	mtk_venc_pmqos_prelock(ctx, core_id);
	spin_lock_irqsave(&ctx->dev->irqlock, *flags);
	ctx->dev->curr_enc_ctx[core_id] = ctx;
	spin_unlock_irqrestore(&ctx->dev->irqlock, *flags);
	mtk_venc_pmqos_begin_frame(ctx, core_id);
	return 0;
}
EXPORT_SYMBOL_GPL(venc_encode_prepare);

int venc_lock(void *ctx_lock, int core_id, bool sec)
{
	struct mtk_vcodec_ctx *ctx = (struct mtk_vcodec_ctx *)ctx_lock;

	if (!ctx || (unsigned int)core_id >= MTK_VENC_HW_NUM)
		return -EINVAL;
	if (gce_pending[core_id])
		return 1;
	return mtk_venc_lock(ctx, core_id, sec);
}
EXPORT_SYMBOL_GPL(venc_lock);

void venc_encode_unprepare(void *ctx_unprepare,
	unsigned int core_id, unsigned long *flags)
{
	struct mtk_vcodec_ctx *ctx = (struct mtk_vcodec_ctx *)ctx_unprepare;

	if (ctx == NULL || core_id >= MTK_VENC_HW_NUM)
		return;

#ifdef CONFIG_VIDEO_MEDIATEK_VCU
	/* A direct POWER_OFF cannot retire an outstanding GCE batch. */
	if (gce_pending[core_id])
		return;
#endif
	if (ctx->dev->curr_enc_ctx[core_id] != ctx)
		return;

	mtk_venc_pmqos_end_frame(ctx, core_id);
	spin_lock_irqsave(&ctx->dev->irqlock, *flags);
	ctx->dev->curr_enc_ctx[core_id] = NULL;
	spin_unlock_irqrestore(&ctx->dev->irqlock, *flags);
	mtk_vcodec_enc_clock_off(ctx, core_id);
	chopin_codec_dma_put(&ctx->dev->plat_dev->dev);
}
EXPORT_SYMBOL_GPL(venc_encode_unprepare);

void venc_unlock(void *ctx_unlock, int core_id)
{
	struct mtk_vcodec_ctx *ctx = (struct mtk_vcodec_ctx *)ctx_unlock;

	if (!ctx || (unsigned int)core_id >= MTK_VENC_HW_NUM || gce_pending[core_id])
		return;
	mtk_venc_unlock(ctx, core_id);
}
EXPORT_SYMBOL_GPL(venc_unlock);

void venc_encode_pmqos_gce_begin(void *ctx_begin,
	unsigned int core_id, int job_cnt)
{
	if (core_id >= MTK_VENC_HW_NUM || job_cnt < 0)
		return;
	gce_pending[core_id] = job_cnt + 1;
	mtk_venc_pmqos_gce_flush(ctx_begin, core_id, job_cnt);
}
EXPORT_SYMBOL_GPL(venc_encode_pmqos_gce_begin);

void venc_encode_pmqos_gce_end(void *ctx_end,
	unsigned int core_id, int job_cnt)
{
	struct mtk_vcodec_ctx *ctx = ctx_end;
	unsigned long flags;

	if (!ctx || core_id >= MTK_VENC_HW_NUM || job_cnt <= 0 || !gce_pending[core_id])
		return;
	gce_pending[core_id] = job_cnt - 1;
	if (!gce_pending[core_id]) {
		/* The last job owns the paired unprepare immediately following. */
		spin_lock_irqsave(&ctx->dev->irqlock, flags);
		ctx->dev->curr_enc_ctx[core_id] = ctx;
		spin_unlock_irqrestore(&ctx->dev->irqlock, flags);
	}
	mtk_venc_pmqos_gce_done(ctx_end, core_id, job_cnt);
}
EXPORT_SYMBOL_GPL(venc_encode_pmqos_gce_end);

int venc_if_encode(struct mtk_vcodec_ctx *ctx,
	enum venc_start_opt opt, struct venc_frm_buf *frm_buf,
	struct mtk_vcodec_mem *bs_buf,
	struct venc_done_result *result)
{
	int ret = 0;

	if (ctx->drv_handle == 0)
		return 0;

	ret = ctx->enc_if->encode(ctx->drv_handle, opt, frm_buf,
							  bs_buf, result);

	return ret;
}

int venc_if_deinit(struct mtk_vcodec_ctx *ctx)
{
	int ret = 0;

	if (ctx->drv_handle == 0)
		return 0;

	ret = ctx->enc_if->deinit(ctx->drv_handle);

#ifdef CONFIG_VIDEO_MEDIATEK_VCU
	/* vcu_enc_clear_ctx has drained all jobs belonging to this context,
	 * even on a failed DEINIT. Other contexts can still share a batch.
	 */
	vcu_get_gce_lock(ctx->dev->vcu_plat_dev, VCU_VENC);
	for (unsigned int i = 0; i < MTK_VENC_HW_NUM; i++) {
		unsigned long flags;

		if (ctx->dev->curr_enc_ctx[i] != ctx)
			continue;
		if (gce_pending[i]) {
			spin_lock_irqsave(&ctx->dev->irqlock, flags);
			ctx->dev->curr_enc_ctx[i] = NULL;
			spin_unlock_irqrestore(&ctx->dev->irqlock, flags);
			continue;
		}
		venc_encode_unprepare(ctx, i, &flags);
		venc_unlock(ctx, i);
	}
	vcu_put_gce_lock(ctx->dev->vcu_plat_dev, VCU_VENC);
#endif

	ctx->drv_handle = 0;

	mtk_venc_deinit_ctx_pm(ctx);

	return ret;
}
