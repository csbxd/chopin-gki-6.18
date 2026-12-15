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
#define K10A_VERSION 1u

/* Dim startup pattern. Each of the three channels has 24 distinct values. */
static inline __u32 k10a_test_color(__u32 id)
{
	__u32 red = 20 + id * 2;
	__u32 green = 24 + 2 * ((id * 13) % 24);
	__u32 blue = 28 + 2 * ((id * 17 + 7) % 24);

	return 0xff000000u | (red << 16) | (green << 8) | blue;
}

struct k10a_buffer {
	__u32 slot;
	__u32 ticket;
};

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

/* Timing-only mode for the original simple framebuffer. No page mapping. */
struct k10a_window {
	__u32 lower;
	__u32 sequence;
	__aligned_u64 cutoff_ns;
};

#define K10A_CAPS	_IOR('F', 0x76, struct k10a_caps)
#define K10A_ACQUIRE	_IOR('F', 0x77, struct k10a_buffer)
#define K10A_SUBMIT	_IOW('F', 0x78, struct k10a_buffer)
#define K10A_DISCARD	_IOW('F', 0x79, struct k10a_buffer)
#define K10A_VSYNC	_IOR('F', 0x7a, struct k10a_pulse)
#define K10A_WINDOW	_IOWR('F', 0x7b, struct k10a_window)

#endif
