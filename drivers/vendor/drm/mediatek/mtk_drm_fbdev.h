/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MTK_DRM_FBDEV_H
#define MTK_DRM_FBDEV_H

#include <linux/types.h>

struct drm_device;
struct drm_gem_object;

int mtk_fbdev_init(struct drm_device *dev);
void mtk_fbdev_fini(struct drm_device *dev);
void mtk_fbdev_set_suspend(struct drm_device *dev, int state);
int pan_display_test(int frame_num, int bpp);
bool mtk_drm_fbdev_is_fbdev_bo(struct drm_device *dev, struct drm_gem_object *bo);
bool mtk_drm_lcm_is_connect(void);
int _parse_tag_videolfb(unsigned int *vramsize, phys_addr_t *fb_base, unsigned int *fps);
int try_free_fb_buf(struct drm_device *dev);

#endif /* MTK_DRM_FBDEV_H */
