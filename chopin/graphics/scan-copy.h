// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../chopin-present.h"
#include <arm_neon.h>
#include <stddef.h>
#include <cstdint>

// RGBA and the LK BGRA buffer both have 1088 pixels of physical pitch.
// Swapping the two halfwords followed by a byte select preserves G and A.
static inline void k10aCopy(uint32_t* __restrict dst, const uint32_t* __restrict src,
                            size_t pixels = K10A_BYTES / 4) {
    static_assert(K10A_BYTES % 64 == 0);
    const uint16x8_t mask = vdupq_n_u16(0x00ff);
    for (size_t i = 0; i < pixels; i += 16) {
        uint32x4x4_t data = vld1q_u32_x4(src + i);
        for (int j = 0; j < 4; ++j) {
            uint16x8_t a = vreinterpretq_u16_u32(data.val[j]);
            data.val[j] = vreinterpretq_u32_u16(vbslq_u16(mask, vrev32q_u16(a), a));
        }
        vst1q_u32_x4(dst + i, data);
    }
}
