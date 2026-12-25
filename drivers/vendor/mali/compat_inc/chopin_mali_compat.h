/* SPDX-License-Identifier: GPL-2.0 */
#ifndef CHOPIN_MALI_COMPAT_H
#define CHOPIN_MALI_COMPAT_H

#include <linux/version.h>
#include <linux/mm.h>
#include <linux/fs.h>
#include <linux/string.h>
#include <linux/timer.h>
#include <linux/hrtimer.h>
#include <linux/shrinker.h>
#include <linux/dma-buf.h>
#include <linux/dma-resv.h>
#include <linux/iosys-map.h>
#include <linux/highmem.h>
#include <linux/sched/mm.h>

#ifndef del_timer
#define del_timer(t) timer_delete(t)
#ifndef FMODE_UNSIGNED_OFFSET
#define FMODE_UNSIGNED_OFFSET 0
#endif
#endif
#ifndef del_timer_sync
#define del_timer_sync(t) timer_delete_sync(t)
#ifndef FMODE_UNSIGNED_OFFSET
#define FMODE_UNSIGNED_OFFSET 0
#endif
#endif
#ifndef strlcpy
#define strlcpy strscpy
#ifndef FMODE_UNSIGNED_OFFSET
#define FMODE_UNSIGNED_OFFSET 0
#endif
#endif
#ifndef no_llseek
#define no_llseek noop_llseek
#ifndef FMODE_UNSIGNED_OFFSET
#define FMODE_UNSIGNED_OFFSET 0
#endif
#endif
#ifndef __GFP_ATOMIC
#define __GFP_ATOMIC __GFP_HIGH
#ifndef FMODE_UNSIGNED_OFFSET
#define FMODE_UNSIGNED_OFFSET 0
#endif
#endif

/* Linux 6.13+ replaced hrtimer_init() with hrtimer_setup() — shim both! */
static inline enum hrtimer_restart chopin_hrtimer_noop(struct hrtimer *t)
{
	return HRTIMER_NORESTART;
}
static inline void chopin_hrtimer_init(struct hrtimer *timer, clockid_t clock_id,
				       enum hrtimer_mode mode)
{
	hrtimer_setup(timer, chopin_hrtimer_noop, clock_id, mode);
}
#define hrtimer_init(t, c, m) chopin_hrtimer_init((t), (c), (m))
#define hrtimer_init_on_stack(t, c, m) hrtimer_setup_on_stack((t), chopin_hrtimer_noop, (c), (m))

#ifndef FMODE_UNSIGNED_OFFSET
#define FMODE_UNSIGNED_OFFSET 0
#endif
#endif
