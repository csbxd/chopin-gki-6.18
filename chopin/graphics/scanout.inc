// SPDX-License-Identifier: Apache-2.0
// Included in AOSP gralloc.default's framebuffer.cpp only for this board.
#include "primary.h"

namespace {
struct Scanout {
    int fd = -1;
    int rate = 0;
    chopin::Primary primary;
    std::once_flag start;
    bool staged = false;

    void connect() {
        if (fd >= 0) return;
        int reader = open(K10A_PRESENT_NODE, O_RDONLY | O_CLOEXEC);
        k10a_caps info{};
        if (reader < 0 || ioctl(reader, K10A_CAPS, &info) ||
            info.version != K10A_VERSION || info.pages != 0 || info.stride != K10A_STRIDE ||
            info.period_ns < 8000000 || info.period_ns > 17400000) {
            ALOGW("K10A fb0 fallback, timing disabled: %d", errno);
            if (reader >= 0) close(reader);
            return;
        }
        fd = reader;
        rate = (1000000000000ULL + info.period_ns / 2) / info.period_ns;
        ALOGI("K10A timed primary ready: %d mHz", rate);
    }

    int submit(const uint32_t* pixels, uint32_t* dest) {
        std::call_once(start, [this]{staged = primary.start(fd);});
        if (!staged) return -ENOMEM;
        return primary.queue(pixels, dest);
    }
};

Scanout displayQueue;
} // namespace
