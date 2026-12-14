/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_SCP_WIRE_H
#define CHOPIN_SCP_WIRE_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/string.h>
#else
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
#endif

#define K10A_PACKET_BYTES 34U
#define K10A_RECORD_BYTES 44U
#define K10A_HEADER_BYTES 16U
#define K10A_FIFO_BYTES (((0x100000U - K10A_HEADER_BYTES) / K10A_RECORD_BYTES) * K10A_RECORD_BYTES)

static inline void k10a_le32(u8 *dst, u32 value)
{
	dst[0] = value;
	dst[1] = value >> 8;
	dst[2] = value >> 16;
	dst[3] = value >> 24;
}

/* NanoHub feeds little-endian words, zero-padded at the end, into a
 * non-reflected MSB-first CRC engine. No post-conditioning.
 */
static inline u32 k10a_crc(const u8 *bytes, unsigned int length)
{
	u32 state = ~0U;
	unsigned int j;

	while (length) {
		for (j = 0; j < 4 && length; ++j, --length)
			state ^= (u32)*bytes++ << (8 * j);
		for (j = 0; j < 32; j++)
			state = (state << 1) ^ ((state >> 31) ? 0x04c11db7U : 0);
	}
	return state;
}

static inline void k10a_nano_config(u8 *out, u32 sequence, u8 type, bool enable, u32 rate)
{
	memset(out, 0, K10A_PACKET_BYTES);
	out[0] = 0x31;
	k10a_le32(out + 1, sequence);
	k10a_le32(out + 5, 0x1091);
	out[9] = 20;
	k10a_le32(out + 10, 0x300);
	k10a_le32(out + 22, rate);
	out[26] = type;
	out[27] = enable;
	k10a_le32(out + 30, k10a_crc(out, 30));
}

static inline bool k10a_fifo_valid(u32 read, u32 write, u32 size)
{
	return size == K10A_FIFO_BYTES && read < size && write < size &&
		!(read % K10A_RECORD_BYTES) && !(write % K10A_RECORD_BYTES);
}

static inline u32 k10a_next(u32 pos)
{
	pos += K10A_RECORD_BYTES;
	return pos == K10A_FIFO_BYTES ? 0 : pos;
}
#endif
