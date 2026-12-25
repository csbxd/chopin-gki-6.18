/* SPDX-License-Identifier: GPL-2.0 */
#ifndef CHOPIN_APUSYS_COMPAT_H
#define CHOPIN_APUSYS_COMPAT_H

#include <linux/version.h>
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <linux/compat.h>
#include <linux/time64.h>
#include <linux/timekeeping.h>
#include <linux/fs.h>
#include <linux/device.h>
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/scatterlist.h>
#include <linux/timer.h>
#include <linux/hrtimer.h>
#include <linux/pm_wakeup.h>
#include <linux/string.h>

#define timespec timespec64
#define timeval  __kernel_old_timeval

static inline void getnstimeofday(struct timespec64 *ts)
{
	ktime_get_real_ts64(ts);
}
static inline void do_gettimeofday(struct __kernel_old_timeval *tv)
{
	struct timespec64 ts;
	ktime_get_real_ts64(&ts);
	tv->tv_sec = ts.tv_sec;
	tv->tv_usec = ts.tv_nsec / 1000;
}

#ifndef del_timer
#define del_timer(t) timer_delete(t)
#endif
#ifndef del_timer_sync
#define del_timer_sync(t) timer_delete_sync(t)
#endif
#ifndef strlcpy
#define strlcpy strscpy
#endif
#ifndef no_llseek
#define no_llseek noop_llseek
#endif

static inline void chopin_apu_hrtimer_init(struct hrtimer *t, clockid_t c, enum hrtimer_mode m)
{
	hrtimer_setup(t, NULL, c, m);
}
#define hrtimer_init(t, c, m) chopin_apu_hrtimer_init((t), (c), (m))

static inline void chopin_ws_init(struct wakeup_source *ws, const char *name)
{
	if (ws) {
		memset(ws, 0, sizeof(*ws));
		ws->name = name;
	}
}
static inline void chopin_ws_trash(struct wakeup_source *ws) {}
#define wakeup_source_init(ws, name) chopin_ws_init(ws, name)
#define wakeup_source_trash(ws) chopin_ws_trash(ws)


#include <linux/sched/clock.h>
#include <linux/io.h>
#include <linux/bitmap.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/of.h>
#include <linux/kmemleak.h>

#ifndef ioremap_nocache
#define ioremap_nocache ioremap
#endif
#ifndef PDE_DATA
#define PDE_DATA(i) pde_data(i)
#endif
#ifndef kmemleak_no_scan
#define kmemleak_no_scan(p) do {} while (0)
#endif

static inline unsigned int bitmap_to_u32array(u32 *buf, unsigned int nwords,
					      const unsigned long *bitmap, unsigned int nbits)
{
	bitmap_to_arr32(buf, bitmap, min(nbits, nwords * 32));
	return DIV_ROUND_UP(min(nbits, nwords * 32), 32);
}
static inline unsigned int bitmap_from_u32array(unsigned long *bitmap, unsigned int nbits,
						const u32 *buf, unsigned int nwords)
{
	bitmap_from_arr32(bitmap, buf, min(nbits, nwords * 32));
	return min(nbits, nwords * 32);
}

typedef int mm_segment_t;
#define get_fs() (0)
#define get_ds() (0)
#define set_fs(x) do { (void)(x); } while (0)
#ifndef PM_QOS_DDR_OPP
#define PM_QOS_DDR_OPP 0
#define PM_QOS_DDR_OPP_DEFAULT_VALUE 0
#endif


#include <linux/platform_device.h>
#include <linux/random.h>
#define ktime_get_ts(ts) ktime_get_ts64(ts)
#define timespec_to_ns(ts) timespec64_to_ns(ts)
#define get_random_int() get_random_u32()

#endif
