// SPDX-License-Identifier: GPL-2.0-only
#include <linux/io.h>
#include <linux/moduleparam.h>
#include <linux/mm.h>
#include <linux/of.h>
#include <drm/drm_device.h>
#include <drm/drm_framebuffer.h>
#include "mtk_drm_drv.h"
#include "mtk_drm_fb.h"
#include "mtk_drm_fbdev.h"
#include "mtk_drm_gem.h"
#include "mtk_drm_assert.h"
#include "mtk_log.h"

/* Which of the copied LK planes contained non-black RGB data? */
static unsigned int lk_rgb_planes;
module_param_named(lk_rgb_planes, lk_rgb_planes, uint, 0444);

struct tag_videolfb {
	u64 fb_base;
	u32 islcmfound;
	u32 fps;
	u32 vram;
	char lcmname[1];
};

bool mtk_drm_lcm_is_connect(void)
{
	struct device_node *chosen_node;
	const struct tag_videolfb *videolfb_tag;
	int size = 0;

	chosen_node = of_find_node_by_path("/chosen");
	if (chosen_node) {
		videolfb_tag = of_get_property(chosen_node, "atag,videolfb", &size);
		of_node_put(chosen_node);
		if (videolfb_tag && size >= (int)offsetof(struct tag_videolfb, lcmname))
			return !!videolfb_tag->islcmfound;
	}
	/* Chopin panel is always connected on LK boot even if atag,videolfb is absent */
	return true;
}

int _parse_tag_videolfb(unsigned int *vramsize, phys_addr_t *fb_base,
			unsigned int *fps)
{
	struct device_node *chosen_node;
	const struct tag_videolfb *videolfb_tag;
	int size = 0;

	if (fps)
		*fps = 6000;
	chosen_node = of_find_node_by_path("/chosen");
	if (chosen_node) {
		videolfb_tag = of_get_property(chosen_node, "atag,videolfb", &size);
		of_node_put(chosen_node);
		if (videolfb_tag && size >= (int)offsetof(struct tag_videolfb, lcmname)) {
			if (vramsize)
				*vramsize = videolfb_tag->vram;
			if (fb_base)
				*fb_base = videolfb_tag->fb_base;
			if (fps)
				*fps = videolfb_tag->fps ? videolfb_tag->fps : 6000;
			return 0;
		}
	}
	return -1;
}

static void free_fb_buf(struct kref *kref)
{
	/* Reserved LK FB memblock is nomap on chopin GKI 6.18; do not free_reserved_area */
}

int try_free_fb_buf(struct drm_device *dev)
{
	struct mtk_drm_private *priv = dev ? dev->dev_private : NULL;

	if (!priv)
		return -1;
	return kref_put(&priv->kref_fb_buf, free_fb_buf);
}

int mtk_fbdev_init(struct drm_device *dev)
{
	struct mtk_drm_private *priv = dev->dev_private;
	struct mtk_drm_gem_obj *mtk_gem;
	phys_addr_t fb_base = 0;
	unsigned int vramsize = 0, fps = 0;
	size_t fb_size = ALIGN(1080, 32) * ALIGN(2400, 32) * 4;
	size_t alloc_size = fb_size;
	bool valid_lk_fb = false;

	if (!dev->mode_config.num_crtc || !dev->mode_config.num_connector || !priv)
		return -EINVAL;

	kref_init(&priv->kref_fb_buf);
	if (_parse_tag_videolfb(&vramsize, &fb_base, &fps) == 0 &&
	    fb_base && vramsize >= fb_size) {
		/* Match stock 4.14 triple-buffer boot logo layout (ALIGN_TO_32(1080)xALIGN_TO_32(2400)x4x3)
		 * so OVL_REPLACE_BOOTUP_MVA (layer_addr - fb_base + fb_mva) lands inside our copied LK logo!
		 */
		alloc_size = min_t(size_t, vramsize, fb_size * 3);
		valid_lk_fb = true;
	}
	mtk_gem = mtk_drm_gem_create(dev, alloc_size, valid_lk_fb);
	if (!IS_ERR(mtk_gem)) {
		priv->fbdev_bo = &mtk_gem->base;
		if (valid_lk_fb && mtk_gem->kvaddr) {
			/* mblock-17-framebuffer lies in System RAM (pfn_valid == true);
			 * use MEMREMAP_WB directly to avoid ARM64 memremap(WC) WARN_ON taint.
			 */
			unsigned long map_flags = pfn_valid(PHYS_PFN(fb_base)) ?
						  MEMREMAP_WB : MEMREMAP_WC;
			void *lk_va = memremap(fb_base, alloc_size, map_flags);

			if (!lk_va && map_flags == MEMREMAP_WC)
				lk_va = memremap(fb_base, alloc_size, MEMREMAP_WB);
			if (lk_va) {
				size_t off;

				memcpy(mtk_gem->kvaddr, lk_va, alloc_size);
				for (off = 0; off + fb_size <= alloc_size; off += fb_size) {
					const u32 *pixels = lk_va + off;
					size_t i;

					for (i = 0; i < fb_size / sizeof(*pixels); i += 31)
						if (pixels[i] & 0xffffff) {
							lk_rgb_planes |= BIT(off / fb_size);
							break;
						}
				}
				memunmap(lk_va);
				DDPMSG("%s: copied LK boot logo (%zu bytes) from %pa -> dma_addr=%pad\n",
				       __func__, alloc_size, &fb_base, &mtk_gem->dma_addr);
			} else {
				DDPPR_ERR("%s: memremap(%pa, %zu) failed\n",
					  __func__, &fb_base, alloc_size);
			}
		} else {
			DDPMSG("%s: allocated boot handoff fbdev_bo dma_addr=%pad\n",
			       __func__, &mtk_gem->dma_addr);
		}
	} else {
		DDPPR_ERR("%s: fbdev_bo alloc failed (%ld), continuing without boot fb\n",
			  __func__, PTR_ERR(mtk_gem));
		priv->fbdev_bo = NULL;
	}
#if !defined(CONFIG_DRM_MTK_DISABLE_AEE_LAYER)
	mtk_drm_assert_fb_init(dev, 1080, 2400);
#endif
	DDPMSG("%s: GKI 6.18 native /dev/dri/card0 ready\n", __func__);
	return 0;
}

void mtk_fbdev_fini(struct drm_device *dev)
{
	mtk_drm_fb_gem_release(dev);
}

void mtk_fbdev_set_suspend(struct drm_device *dev, int state)
{
}

int pan_display_test(int frame_num, int bpp)
{
	return 0;
}

bool mtk_drm_fbdev_is_fbdev_bo(struct drm_device *dev, struct drm_gem_object *bo)
{
	struct mtk_drm_private *priv = dev ? dev->dev_private : NULL;
	return priv && priv->fbdev_bo && priv->fbdev_bo == bo;
}
