// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "layout.h"
#include <cutils/native_handle.h>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace chopin {

// One backing image, no process addresses or client-provided layout offsets.
struct Wire {
    static constexpr uint32_t tag = fourcc('C','H','P','4');
    uint32_t magic, version;
    Descriptor desc;
    uint64_t id;
    char name[96];
};
static_assert(sizeof(Wire) == 136);
constexpr int wireInts = sizeof(Wire) / sizeof(int);

// MTK's camera extension queries scalar fields starting at byte 28 of
// native_handle_t. For camera buffers only, fd 1 aliases the same pixel
// storage as fd 0. Both are transported as real descriptors by Binder.
struct CameraPrefix {
    uint32_t padding[2], width, height, format, stride, rows;
    uint32_t byteStride, visibleRows, bytes, reserved;
    uint32_t usage[2], consumer[2], zeros[2], requested, alignment;
};
static_assert(sizeof(native_handle_t) == 12 && sizeof(CameraPrefix) == 76);
constexpr int cameraInts = wireInts + int(sizeof(CameraPrefix) / sizeof(int));
inline CameraPrefix cameraPrefix(const Descriptor& d, const Layout& l) {
    CameraPrefix p{};
    p.width = d.width;
    p.rows = p.visibleRows = p.height = d.height;
    p.format = semiPlanar(l) ? uint32_t(NV21) : l.chromaStride ? uint32_t(YV12) :
               d.format == FLEX ? uint32_t(RGBX) : d.format;
    p.stride = l.stride;
    p.byteStride = l.stride * l.bytes;
    p.bytes = l.pixels;
    p.usage[0] = p.consumer[0] = uint32_t(d.usage);
    p.usage[1] = p.consumer[1] = uint32_t(d.usage >> 32);
    p.requested = d.format;
    p.alignment = d.format == FLEX ? 0 : 64;
    return p;
}

inline bool readWire(const native_handle_t* h, Wire& w, Layout& l) {
    if (!h || h->version != sizeof(native_handle_t)) return false;
    const bool camera = h->numFds == 2 && h->numInts == cameraInts;
    if (!camera && (h->numFds != 1 || h->numInts != wireInts)) return false;
    if (h->data[0] < 0) return false;
    memcpy(&w, h->data + h->numFds + h->numInts - wireInts, sizeof(w));
    const bool internal = w.version == 2 && !cameraBuffer(w.desc);
    if (w.magic != Wire::tag || (!internal && w.version != 1) || w.name[sizeof(w.name) - 1] ||
        !w.id || !layout(w.desc, l) || (cameraBuffer(w.desc) || internal) != camera) return false;
    if (!camera) return true;
    const auto p = cameraPrefix(w.desc, l);
    struct stat a{}, b{};
    return !memcmp(&p, h->data + 2, sizeof(p)) && h->data[1] >= 0 &&
           h->data[0] != h->data[1] && !fstat(h->data[0], &a) && !fstat(h->data[1], &b) &&
           a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_ino == w.id && a.st_size == l.total;
}

inline bool validSize(int fd, const Layout& l) {
    struct stat st{};
    return !fstat(fd, &st) && st.st_size == l.total;
}

} // namespace chopin
