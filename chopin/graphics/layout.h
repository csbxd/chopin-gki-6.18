// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace chopin {

// Public Android formats used by the boot framebuffer, EGL, Camera2 and C2.
enum : uint32_t {
    RGBA = 1, RGBX = 2, RGB = 3, RGB565 = 4, BGRA = 5, FP16 = 22,
    NV21 = 17, BLOB = 33, FLEX = 34, YUV420 = 35, RGB10 = 43, YV12 = 0x32315659,
};

constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return uint32_t(a) | (uint32_t(b) << 8) | (uint32_t(c) << 16) | (uint32_t(d) << 24);
}

struct Descriptor {
    uint32_t width, height, format, reserved;
    uint64_t usage;
};

// The last page is outside all image planes. Mutable metadata and the
// framework's reserved region never determine strides, offsets or lengths.
struct Layout {
    uint32_t fourcc, bytes, stride, rows, chromaStride, vOffset, uOffset;
    uint32_t pixels, metaOffset, total;
};

constexpr uint64_t alignUp(uint64_t value, uint64_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

constexpr uint32_t page = 4096;
constexpr uint32_t maxBuffer = 256u << 20;
constexpr uint32_t maxReserved = 1u << 20;
constexpr uint64_t protectedUsage = 0x4000;

inline bool cameraBuffer(const Descriptor& d) {
    return d.format == NV21 ||
           ((d.usage & 0x60000) && (d.format == YUV420 || d.format == FLEX ||
                                    d.format == YV12 || d.format == BLOB));
}

inline bool semiPlanar(const Layout& l) {
    return l.fourcc == fourcc('N','V','2','1');
}

inline bool layout(const Descriptor& d, Layout& l) {
    l = {};
    if (!d.width || !d.height || d.reserved > maxReserved || (d.usage & protectedUsage))
        return false;
    if (d.format == BLOB) {
        if (d.height != 1 || d.width > maxBuffer) return false;
    } else if (d.width > 16384 || d.height > 16384) {
        return false;
    }
    uint32_t format = d.format;
    if (format == FLEX) format = cameraBuffer(d) ? NV21 : RGBX;
    if (format == YUV420 && cameraBuffer(d)) format = NV21;
    switch (format) {
    case RGBA: l.fourcc = fourcc('A','B','2','4'); l.bytes = 4; break;
    case RGBX: l.fourcc = fourcc('X','B','2','4'); l.bytes = 4; break;
    case BGRA: l.fourcc = fourcc('A','R','2','4'); l.bytes = 4; break;
    case RGB: l.fourcc = fourcc('B','G','2','4'); l.bytes = 3; break;
    case RGB565: l.fourcc = fourcc('R','G','1','6'); l.bytes = 2; break;
    case RGB10: l.fourcc = fourcc('A','B','3','0'); l.bytes = 4; break;
    case FP16: l.fourcc = fourcc('A','B','4','H'); l.bytes = 8; break;
    case BLOB: l.fourcc = fourcc('R','8',' ',' '); l.bytes = 1; break;
    case YV12:
    case NV21:
    case YUV420:
        if ((d.width | d.height) & 1) return false;
        l.fourcc = format == NV21 ? fourcc('N','V','2','1') : fourcc('Y','V','1','2');
        l.bytes = 1;
        break;
    default: return false;
    }
    l.stride = format == BLOB ? d.width : alignUp(d.width, l.bytes == 3 ? 64 : 64 / l.bytes);
    l.rows = format == BLOB ? 1 : alignUp(d.height, 16);
    uint64_t size = uint64_t(l.rows) * l.stride * l.bytes;
    if (size > maxBuffer) return false;
    if (format == YV12 || format == YUV420 || format == NV21) {
        // Android's YV12 contract locates Cr immediately after the visible
        // luma rows. Keep the trailing padding outside all three planes.
        l.rows = d.height;
        l.chromaStride = format == NV21 ? l.stride : alignUp(l.stride / 2, 16);
        l.vOffset = l.stride * l.rows;
        l.uOffset = l.vOffset + (format == NV21 ? 1u : l.chromaStride * l.rows / 2);
        size = uint64_t(l.stride) * l.rows * 3 / 2;
        // The paired MTK allocator pads the tail, not the chroma offset.
        if (cameraBuffer(d)) size = l.stride * (alignUp(l.rows, 32) + 1) * 3 / 2;
    }
    if (!size || size > maxBuffer) return false;
    l.pixels = size;
    l.metaOffset = alignUp(size, page);
    l.total = l.metaOffset + page + alignUp(d.reserved, page);
    return true;
}

} // namespace chopin
