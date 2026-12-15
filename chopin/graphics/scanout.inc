// SPDX-License-Identifier: Apache-2.0
// Included in AOSP gralloc.default's framebuffer.cpp only for this board.
#include "scan-copy.h"
#include <time.h>

namespace {
struct Scanout {
    int fd = -1;
    uint32_t* page[K10A_COUNT]{};
    int rate = 0;
    uint64_t copies = 0, sum = 0, worst = 0;

    void connect() {
        if (fd >= 0) return;
        int display = open(K10A_PRESENT_NODE, O_RDWR | O_CLOEXEC);
        if (display < 0) {
            ALOGW("K10A fb0 fallback, no queue: %d", errno);
            return;
        }
        k10a_caps caps{};
        if (ioctl(display, K10A_CAPS, &caps) || caps.version != K10A_VERSION ||
            caps.pages != K10A_COUNT || caps.stride != K10A_STRIDE ||
            caps.period_ns < 8000000 || caps.period_ns > 17400000) {
            ALOGW("K10A fb0 fallback, no safe EOF: %d", errno);
            close(display);
            return;
        }
        for (uint32_t i = 0; i < K10A_COUNT; i++) {
            void* addr = mmap(nullptr, K10A_BYTES, PROT_WRITE | PROT_READ, MAP_SHARED,
                              display, i * K10A_BYTES);
            if (addr == MAP_FAILED) {
                ALOGW("K10A fb0 fallback, mapping %u: %d", i, errno);
                for (uint32_t j = 0; j < i; j++) munmap(page[j], K10A_BYTES);
                close(display);
                return;
            }
            page[i] = static_cast<uint32_t*>(addr);
        }
        fd = display;
        rate = (1000000000000ULL + caps.period_ns / 2) / caps.period_ns;
        ALOGI("K10A frame queue ready: %d mHz", rate);
    }

    static uint64_t now() {
        timespec t{};
        clock_gettime(CLOCK_MONOTONIC, &t);
        return uint64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
    }

    int submit(const uint32_t* pixels) {
        k10a_buffer item{};
        if (ioctl(fd, K10A_ACQUIRE, &item)) return -errno;
        if (item.slot >= K10A_COUNT) return -EPROTO;
        uint64_t start = now();
        k10aCopy(page[item.slot], pixels);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        if (ioctl(fd, K10A_SUBMIT, &item)) {
            int err = errno;
            ioctl(fd, K10A_DISCARD, &item);
            return -err;
        }
        uint64_t dt = now() - start;
        sum += dt;
        if (dt > worst) worst = dt;
        if (++copies == 120) {
            ALOGI("K10A frame queue 120 copies avg_us=%u max_us=%u",
                  unsigned(sum / 120000), unsigned(worst / 1000));
            copies = sum = worst = 0;
        }
        return 0;
    }
};
Scanout displayQueue;
} // namespace
