// SPDX-License-Identifier: Apache-2.0
// Included in AOSP gralloc.default's framebuffer.cpp only for this board.
#include "scan-copy.h"
#include "primary.h"
#include <time.h>

namespace {
struct Scanout {
    int fd = -1;
    uint32_t* page[K10A_COUNT]{};
    int rate = 0;
    uint64_t copies = 0, sum = 0, worst = 0;
    uint32_t verified = 0;
    bool timed = false;
    chopin::Primary primary;

    static bool palette(const uint32_t* ptr, unsigned slot) {
        // This table is produced once before Android starts. On compositor
        // restart it may already contain previously submitted frames.
        const volatile uint32_t* p = ptr;
        for (unsigned j = 0; j < 4; j++) {
            for (unsigned half = 0; half < 2; half++) {
                unsigned level = 16 + 2 * (((slot + 1) % 3) * 8 + j * 2 + half);
                unsigned y = 600 * j + 300;
                unsigned x = 540 * half + 270;
                if (p[y * (K10A_STRIDE / 4) + x] != (0xff000000u | 0x010101u * level))
                    return false;
            }
        }
        return true;
    }

    void connect() {
        if (fd >= 0) return;
        int display = open(K10A_PRESENT_NODE, O_RDWR | O_CLOEXEC);
        if (display < 0 && errno == EOPNOTSUPP) {
            int reader = open(K10A_PRESENT_NODE, O_RDONLY | O_CLOEXEC);
            k10a_caps info{};
            if (reader >= 0 && !ioctl(reader, K10A_CAPS, &info) &&
                info.version == K10A_VERSION && !info.pages && info.stride == K10A_STRIDE &&
                info.period_ns >= 8000000 && info.period_ns <= 17400000 && primary.start(reader)) {
                fd = reader;
                timed = true;
                rate = (1000000000000ULL + info.period_ns / 2) / info.period_ns;
                ALOGI("K10A timed primary ready: %d mHz", rate);
                return;
            }
            if (reader >= 0) close(reader);
        }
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
        unsigned palettePages = 0;
        for (uint32_t i = 0; i < K10A_COUNT; i++)
            if (palette(page[i], i)) palettePages |= 1u << i;
        ALOGI("K10A mapped test page mask=%u", palettePages);
        ALOGI("K10A frame queue ready: %d mHz", rate);
    }

    static uint64_t now() {
        timespec t{};
        clock_gettime(CLOCK_MONOTONIC, &t);
        return uint64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
    }

    int submit(const uint32_t* pixels, uint32_t* dest) {
        if (timed) return primary.queue(pixels, dest);
        k10a_buffer item{};
        if (ioctl(fd, K10A_ACQUIRE, &item)) return -errno;
        if (item.slot >= K10A_COUNT) return -EPROTO;
        uint64_t start = now();
        k10aCopy(page[item.slot], pixels);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        if (!(verified & (1u << item.slot))) {
            const volatile uint32_t* mapped = page[item.slot];
            unsigned wrong = 0;
            for (uint32_t y = 0; y < K10A_HEIGHT; y += 53) {
                for (uint32_t x = 0; x < K10A_WIDTH; x += 29) {
                    const auto i = y * K10A_STRIDE / 4 + x;
                    const uint32_t p = pixels[i];
                    const uint32_t bgra = (p & 0xff00ff00u) | ((p & 255u) << 16) | ((p >> 16) & 255u);
                    wrong += mapped[i] != bgra;
                }
            }
            ALOGI("K10A first copy slot=%u mismatches=%u", item.slot, wrong);
            if (wrong) {
                ioctl(fd, K10A_DISCARD, &item);
                return -EIO;
            }
            verified |= 1u << item.slot;
        }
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
