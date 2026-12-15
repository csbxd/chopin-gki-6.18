/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef CHOPIN_PRESENT_H
#define CHOPIN_PRESENT_H
#include <linux/ioctl.h>
#include <linux/types.h>

#define K10A_PRESENT_NODE "/dev/graphics/chopin-present"
#define K10A_WIDTH 1080u
#define K10A_HEIGHT 2400u
#define K10A_STRIDE 4352u
#define K10A_BYTES (K10A_HEIGHT * K10A_STRIDE)
#define K10A_COUNT 3u
#define K10A_VERSION 4u
#define K10A_BANDS 4u

struct k10a_pulse {
	__aligned_u64 monotonic_ns;
	__u32 sequence;
	__u32 period_ns;
};

struct k10a_caps {
	__u32 version;
	__u32 period_ns;
	__u32 stride;
	__u32 pages;
};

/* Only the single write-capable display client may create or retire
 * entries in its own FIFO. No foreign file descriptor is accepted.
 */
#define K10A_FENCE_DEPTH 4u
struct k10a_frame {
	__u32 id;
	__s32 result;
};

/* Timing-only mode for the original simple framebuffer. No page mapping. */
struct k10a_window {
	__u32 lower;
	__u32 sequence;
	__aligned_u64 cutoff_ns;
};

struct k10a_band {
	__u32 index;
	__u32 sequence;
	__aligned_u64 cutoff_ns;
};

#define K10A_CAPS	_IOR('F', 0x76, struct k10a_caps)
#define K10A_VSYNC	_IOR('F', 0x7a, struct k10a_pulse)
#define K10A_WINDOW	_IOWR('F', 0x7b, struct k10a_window)
#define K10A_NEW_FRAME	_IOR('F', 0x7c, struct k10a_frame)
#define K10A_COMPLETE	_IOW('F', 0x7d, struct k10a_frame)
#define K10A_BAND	_IOWR('F', 0x7e, struct k10a_band)

#endif
