// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <string.h>
#include "../chopin/chopin-touch-frame.h"

static void checksum(unsigned char *buf)
{
	buf[64] = 0;
	for (int i = 0; i < 64; i++)
		buf[64] -= buf[i];
}

int main(void)
{
	struct nvt_slot slots[NVT_SLOTS];
	unsigned char buf[NVT_BYTES] = { 0 };

	assert(nvt_decode(buf, slots) == 0);
	for (int i = 0; i < NVT_SLOTS; i++)
		buf[i * 6] = (i + 1) * 8 + 1 + i % 2;
	buf[1] = 1079 >> 4;
	buf[2] = 2399 >> 4;
	buf[3] = 0x7f;
	buf[62] = 4;
	buf[63] = 2;
	checksum(buf);
	assert(nvt_decode(buf, slots) == 1023);
	assert(slots[0].x == 1079 && slots[0].y == 2399);
	assert(slots[0].pressure == 1000 && slots[1].pressure == 512);
	assert(slots[2].pressure == 1 && slots[0].width == 1);
	for (int i = 0; i < NVT_BYTES; i++) {
		buf[i] ^= 1;
		assert(nvt_decode(buf, slots) < 0);
		buf[i] ^= 1;
	}
	buf[3] = 0x8f;
	checksum(buf);
	assert(nvt_decode(buf, slots) < 0);
	buf[3] = 0;
	buf[6] = buf[0];
	checksum(buf);
	assert(nvt_decode(buf, slots) < 0);
	memset(buf, 0xff, 60);
	checksum(buf);
	assert(nvt_decode(buf, slots) == 0);
	buf[0] = 0xf0;
	checksum(buf);
	assert(nvt_decode(buf, slots) < 0);
	return 0;
}
