// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "layout.h"
#include <cutils/native_handle.h>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace chopin {

// Exactly one data fd, no process addresses or client-provided layout offsets.
struct Wire {
    static constexpr uint32_t tag = fourcc('C','H','P','4');
    uint32_t magic, version;
    Descriptor desc;
    uint64_t id;
    char name[96];
};
static_assert(sizeof(Wire) == 136);
constexpr int wireInts = sizeof(Wire) / sizeof(int);

inline bool readWire(const native_handle_t* h, Wire& w, Layout& l) {
    if (!h || h->version != sizeof(native_handle_t) || h->numFds != 1 ||
        h->numInts != wireInts || h->data[0] < 0) return false;
    memcpy(&w, h->data + 1, sizeof(w));
    return w.magic == Wire::tag && w.version == 1 && w.name[sizeof(w.name) - 1] == 0 &&
           w.id && layout(w.desc, l);
}

inline bool validSize(int fd, const Layout& l) {
    struct stat st{};
    return !fstat(fd, &st) && st.st_size == l.total;
}

} // namespace chopin
