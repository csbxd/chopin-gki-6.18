/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _CHOPIN_DRM_COMPAT_H_
#define _CHOPIN_DRM_COMPAT_H_

#include <linux/version.h>
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/sched.h>
#include <linux/sched/clock.h>
#include <linux/ktime.h>
#include <linux/time64.h>
#include <linux/timer.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <linux/dma-mapping.h>
#include <linux/dma-buf.h>
#include <linux/dma-resv.h>
#include <linux/dma-fence.h>
#include <linux/iosys-map.h>
#include <linux/iommu.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_qos.h>
#include <linux/pm_wakeup.h>
#include <linux/kthread.h>
#include <linux/uaccess.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/proc_fs.h>
#include <linux/debugfs.h>
#include <linux/backlight.h>
#include <linux/leds.h>
#include <linux/fb.h>
#include <linux/delay.h>
#include <linux/pinctrl/consumer.h>
#include "mtk-cmdq-mailbox-414.h"
#include "mtk-cmdq-414.h"
#ifndef __MTK_CMDQ_H__
#define __MTK_CMDQ_H__
#endif
#ifndef __MTK_CMDQ_MAILBOX_H__
#define __MTK_CMDQ_MAILBOX_H__
#endif
#include "mmdvfs_pmqos.h"


/* String / timer / wakeup / mm / class / sched compat for Linux 6.18 */
#ifndef strlcpy
#define strlcpy strscpy
#endif

#ifndef from_timer
#define from_timer(var, callback_timer, timer_fieldname) \
	timer_container_of(var, callback_timer, timer_fieldname)
#endif
#ifndef del_timer
#define del_timer(t) timer_delete(t)
#endif
#ifndef del_timer_sync
#define del_timer_sync(t) timer_delete_sync(t)
#endif

#ifndef ioremap_nocache
#define ioremap_nocache ioremap
#endif
#ifndef ioremap_wc
#define ioremap_wc ioremap_wt
#endif

/* 4.14 timespec / timeval compat */
#ifndef _CHOPIN_TIMESPEC_COMPAT
#define _CHOPIN_TIMESPEC_COMPAT
struct chopin_timespec {
	time64_t tv_sec;
	long tv_nsec;
};
#define timespec timespec64
#define getrawmonotonic(ts) ktime_get_raw_ts64(ts)
#define getnstimeofday(ts) ktime_get_real_ts64(ts)
#define timespec_sub(a, b) timespec64_sub((a), (b))
#define timespec_to_ns(ts) timespec64_to_ns(ts)
#define get_monotonic_boottime(ts) ktime_get_boottime_ts64(ts)
#endif

/* 4.14 rtc_time_to_tm -> rtc_time64_to_tm */
#define rtc_time_to_tm(t, tm) rtc_time64_to_tm((time64_t)(t), (tm))

/* 4.14 do_gettimeofday compat */
struct chopin_timeval {
	s64 tv_sec;
	s64 tv_usec;
};
#define timeval chopin_timeval
static inline void do_gettimeofday(struct chopin_timeval *tv)
{
	struct timespec64 ts;
	ktime_get_real_ts64(&ts);
	tv->tv_sec = ts.tv_sec;
	tv->tv_usec = ts.tv_nsec / 1000;
}

/* 4.14 wakeup_source_init / trash -> register / unregister */
static inline void chopin_wakeup_source_init(struct wakeup_source **wsp, const char *name)
{
	*wsp = wakeup_source_register(NULL, name);
}

/* 4.14 class_create(THIS_MODULE, name) -> class_create(name) */
#define chopin_class_create(owner, name) class_create(name)

/* 4.14 file_operations -> proc_ops bridge (used in procfs files) */
/* (procfs files will be updated directly to struct proc_ops) */

/* 4.14 dma_resv / reservation_object compat */
#define reservation_object dma_resv

/* 4.14 DRM compat macros */
#ifndef DRIVER_PRIME
#define DRIVER_PRIME 0
#endif
#ifndef DRM_UNLOCKED
#define DRM_UNLOCKED 0
#endif
#ifndef DRM_CONTROL_ALLOW
#define DRM_CONTROL_ALLOW 0
#endif
#ifndef DRM_MODE_OBJECT_FB
#define DRM_MODE_OBJECT_FB 0xfbfbfbfb
#endif

#ifndef drm_gem_object_unreference_unlocked
#define drm_gem_object_unreference_unlocked(obj) drm_gem_object_put(obj)
#endif
#ifndef drm_gem_object_reference
#define drm_gem_object_reference(obj) drm_gem_object_get(obj)
#endif
#ifndef drm_gem_object_unreference
#define drm_gem_object_unreference(obj) drm_gem_object_put(obj)
#endif
#ifndef drm_dev_unref
#define drm_dev_unref(dev) drm_dev_put(dev)
#endif
#ifndef drm_framebuffer_unreference
#define drm_framebuffer_unreference(fb) drm_framebuffer_put(fb)
#endif
#ifndef drm_framebuffer_reference
#define drm_framebuffer_reference(fb) drm_framebuffer_get(fb)
#endif

/* 4.14 FB_BLANK_* constants (moved/kept in uapi/linux/fb.h) */
#ifndef FB_BLANK_UNBLANK
#define FB_BLANK_UNBLANK 0
#endif
#ifndef FB_BLANK_POWERDOWN
#define FB_BLANK_POWERDOWN 4
#endif

#ifndef PM_QOS_DEFAULT_VALUE
#define PM_QOS_DEFAULT_VALUE (-1)
#endif

/* 4.14 sched_setscheduler_nocheck -> sched_set_fifo / sched_set_normal */
#ifndef SCHED_RR
#define SCHED_RR 2
#endif

#include <drm/drm_fourcc.h>
/* 4.14 DRM_FORMAT_MOD_ARM_AFBC compat */
#ifndef DRM_FORMAT_MOD_ARM_AFBC
#define DRM_FORMAT_MOD_ARM_AFBC(__afbc_mode) fourcc_mod_code(ARM, __afbc_mode)
#endif
#ifndef AFBC_FORMAT_MOD_BLOCK_SIZE_16x16
#define AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 (1ULL)
#endif
#ifndef AFBC_FORMAT_MOD_BLOCK_SIZE_32x8
#define AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 (2ULL)
#endif
#ifndef AFBC_FORMAT_MOD_YTR
#define AFBC_FORMAT_MOD_YTR (1ULL << 4)
#endif
#ifndef AFBC_FORMAT_MOD_SPLIT
#define AFBC_FORMAT_MOD_SPLIT (1ULL << 5)
#endif
#ifndef AFBC_FORMAT_MOD_SPARSE
#define AFBC_FORMAT_MOD_SPARSE (1ULL << 6)
#endif
#ifndef AFBC_FORMAT_MOD_CBR
#define AFBC_FORMAT_MOD_CBR (1ULL << 7)
#endif
#ifndef AFBC_FORMAT_MOD_TILED
#define AFBC_FORMAT_MOD_TILED (1ULL << 8)
#endif
#ifndef AFBC_FORMAT_MOD_SC
#define AFBC_FORMAT_MOD_SC (1ULL << 9)
#endif

/* 4.14 MTK custom DRM formats (if not in upstream drm_fourcc.h) */
#ifndef DRM_FORMAT_ABGR2101010
#define DRM_FORMAT_ABGR2101010 fourcc_code('A', 'B', '3', '0')
#endif
#ifndef DRM_FORMAT_YUYV
#define DRM_FORMAT_YUYV fourcc_code('Y', 'U', 'Y', 'V')
#endif

/* 4.14 MTK custom DRM_MODE_TYPE / MIPI_DSI flags */
#ifndef MIPI_DSI_MODE_EOT_PACKET
#define MIPI_DSI_MODE_EOT_PACKET MIPI_DSI_MODE_NO_EOT_PACKET
#endif

/* 4.14 MTK sync write helper */
#define mt_reg_sync_writel(v, a) do { writel((v), (a)); mb(); } while (0)
#define mt_reg_sync_writew(v, a) do { writew((v), (a)); mb(); } while (0)
#define mt_reg_sync_writeb(v, a) do { writeb((v), (a)); mb(); } while (0)

/* 4.14 MTK AEE / MET / MMP stubs */
#define DB_OPT_DEFAULT 0
#define DB_OPT_FTRACE 0
#define DB_OPT_MMPROFILE_BUFFER 0
#define DB_OPT_DISPLAY_HANG_DUMP 0
#define aee_kernel_exception(mod, fmt, ...) pr_err("mtk_drm_aee[%s]: " fmt, (mod), ##__VA_ARGS__)
#define aee_kernel_warning(mod, fmt, ...) pr_warn("mtk_drm_aee[%s]: " fmt, (mod), ##__VA_ARGS__)
#define aee_kernel_exception_api(file, line, opt, mod, fmt, ...) pr_err("mtk_drm_aee[%s]: " fmt, (mod), ##__VA_ARGS__)
#define aee_kernel_warning_api(file, line, opt, mod, fmt, ...) pr_warn("mtk_drm_aee[%s]: " fmt, (mod), ##__VA_ARGS__)

/* 4.14 DRM_DEBUG / drm_debug compat (removed global drm_debug in 6.x) */
extern unsigned int chopin_drm_debug;

/* Exported helpers implemented in chopin_disp_clk_pwr.c / chopin_lm36273.c */
int chopin_disp_clk_pwr_init(void);
void chopin_disp_clk_pwr_exit(void);
bool chopin_lk_display_active(void);
unsigned int chopin_disp_get_max_backlight(void);
int chopin_disp_smi_enable(int larb_id, const char *user);
int chopin_disp_smi_disable(int larb_id, const char *user);
int chopin_lm36273_init(void);
void chopin_lm36273_exit(void);

int lm36273_bl_bias_conf(void);
int lm36273_bias_enable(int enable, int delayMs);
int lm36273_brightness_set(int level);
int lm36273_reg_read_bytes(char addr, char *buf);
int lm36273_reg_write_bytes(unsigned char addr, unsigned char value);
int lm36273_hbm_set(int hbm_state);

/* Panel dead flag & double click */
bool is_tp_doubleclick_enable(void);
int get_panel_dead_flag(void);
int set_panel_dead_flag(int value);
bool chopin_panel_is_initialized(void *panel);
void chopin_panel_set_initialized(void *panel, bool init);

/* Real CMDQ helpers from chopin_vcodec.ko + local OF event parser */
s32 chopin_cmdq_dev_get_event(struct device *dev, const char *name);
#define cmdq_dev_get_event(dev, name) chopin_cmdq_dev_get_event((dev), (name))

/* K10A panel driver declarations */
extern struct mipi_dsi_driver k10a_42_02_0b_lcm_driver;
extern struct mipi_dsi_driver k10a_36_02_0a_lcm_driver;
extern int chopin_mtk_drm_register_drivers(void);
extern void chopin_mtk_drm_unregister_drivers(void);


/* Linux 6.18 procfs / fs / DRM shims */
#ifndef PDE_DATA
#define PDE_DATA(inode) pde_data(inode)
#endif
#ifndef no_llseek
#define no_llseek noop_llseek
#endif
#ifndef FBINFO_FLAG_DEFAULT
#define FBINFO_FLAG_DEFAULT 0
#endif
#ifndef DRM_PLANE_HELPER_NO_SCALING
#define DRM_PLANE_HELPER_NO_SCALING (1 << 16)
#endif
#ifndef for_each_plane_in_state
#define for_each_plane_in_state(__state, plane, plane_state, __i) \
	for_each_new_plane_in_state((__state), (plane), (plane_state), (__i))
#endif
#ifndef for_each_crtc_in_state
#define for_each_crtc_in_state(__state, crtc, crtc_state, __i) \
	for_each_new_crtc_in_state((__state), (crtc), (crtc_state), (__i))
#endif
#ifndef for_each_connector_in_state
#define for_each_connector_in_state(__state, connector, connector_state, __i) \
	for_each_new_connector_in_state((__state), (connector), (connector_state), (__i))
#endif
#define trace_MMPath(str) do { (void)(str); } while (0)


/* Linux 6.18 DRM/kernel helper shims */
static inline unsigned int drm_format_plane_cpp(u32 format, int plane)
{
	const struct drm_format_info *info = drm_format_info(format);
	if (!info || plane < 0 || plane >= info->num_planes)
		return 0;
	return info->cpp[plane];
}
#ifndef drm_property_unreference_blob
#define drm_property_unreference_blob(blob) drm_property_blob_put(blob)
#endif
#define event_trace_printk(ip, fmt, ...) do { (void)(ip); } while (0)
#ifndef arch_counter_get_cntvct
#define arch_counter_get_cntvct() __arch_counter_get_cntvct()
#endif
/* Legacy PM_QOS_DISP_FREQ votes are in MHz. Zero releases the vote.
 * There is no MMDVFS backend here, and zero CPU latency would block idle.
 */
static inline void pm_qos_add_request(struct pm_qos_request *req, int cls, s32 val) {}
static inline void pm_qos_update_request(struct pm_qos_request *req, s32 val) {}
static inline void pm_qos_remove_request(struct pm_qos_request *req) {}
static inline bool pm_qos_request_active(struct pm_qos_request *req)
{
	return false;
}

/* MTK platform telemetry stubs (SWPM/MET/PMIC LP) */
#define SRCLKEN0 0
#define SRCLKEN2 2
#define HW_LP 1
static inline void pmic_ldo_vio18_lp(int user, int op_mode, int op_en, int op_cfg) { }
static inline void set_swpm_disp_active(bool active) { }
static inline void set_swpm_disp_work(void) { }
struct drm_device;
void disp_dbg_init(struct drm_device *dev);
void disp_dbg_deinit(void);
void disp_dbg_probe(void);


#ifndef drm_mode_object_reference
#define drm_mode_object_reference(obj) drm_mode_object_get(obj)
#endif
#ifndef drm_mode_object_unreference
#define drm_mode_object_unreference(obj) drm_mode_object_put(obj)
#endif
#define drm_vblank_cleanup(dev) do { (void)(dev); } while (0)
#define drm_mode_connector_attach_encoder(c, e) drm_connector_attach_encoder((c), (e))


static inline struct chopin_timeval ktime_to_timeval(ktime_t kt)
{
	struct timespec64 ts = ktime_to_timespec64(kt);
	struct chopin_timeval tv = { .tv_sec = ts.tv_sec, .tv_usec = ts.tv_nsec / 1000 };
	return tv;
}


const char *chopin_get_bootargs(void);
void *chopin_cmdq_mbox_buf_alloc(struct device *dev, dma_addr_t *pa_out);
void chopin_cmdq_mbox_buf_free(struct device *dev, void *va, dma_addr_t pa);
#define cmdq_mbox_buf_alloc(dev, pa) chopin_cmdq_mbox_buf_alloc((dev), (pa))
#define cmdq_mbox_buf_free(dev, va, pa) chopin_cmdq_mbox_buf_free((dev), (va), (pa))

#endif /* _CHOPIN_DRM_COMPAT_H_ */
