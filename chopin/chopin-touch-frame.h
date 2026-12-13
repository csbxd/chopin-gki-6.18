/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_TOUCH_FRAME_H
#define CHOPIN_TOUCH_FRAME_H
/* Shared with the host-side packet tests. Ignore pen/gesture reports. */
#define NVT_SLOTS 10
#define NVT_BYTES 65
struct nvt_slot {
	unsigned short x, y, pressure;
	unsigned char width;
};

static inline int nvt_decode(const unsigned char *p, struct nvt_slot *slots)
{
	unsigned char sum = 0;
	unsigned int i, active = 0;

	for (i = 0; i < NVT_BYTES; i++)
		sum += p[i];
	if (sum || (p[0] != 0xff && (p[0] >> 3) > NVT_SLOTS))
		return -1;
	for (i = 0; i < NVT_SLOTS; i++) {
		const unsigned char *d = p + i * 6;
		unsigned int id = d[0] >> 3, state = d[0] & 7;
		struct nvt_slot *s;

		if (!id || id > NVT_SLOTS || (state != 1 && state != 2))
			continue;
		if (active & (1U << (id - 1)))
			return -1;
		s = &slots[id - 1];
		s->x = d[1] * 16 + (d[3] >> 4);
		s->y = d[2] * 16 + (d[3] & 15);
		if (s->x >= 1080 || s->y >= 2400)
			return -1;
		s->width = d[4] ? d[4] : 1;
		s->pressure = d[5] + (i < 2 ? p[i + 62] * 256 : 0);
		if (!s->pressure)
			s->pressure = 1;
		if (s->pressure > 1000)
			s->pressure = 1000;
		active |= 1U << (id - 1);
	}
	return active;
}
#endif
