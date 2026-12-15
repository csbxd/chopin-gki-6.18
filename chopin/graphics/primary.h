// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "scan-copy.h"
#include <condition_variable>
#include <mutex>
#include <thread>
#include <sys/prctl.h>
#include <sys/resource.h>

namespace chopin {

// Copy complete, cached frames to the known-good primary page. The caller
// retains no reference to SurfaceFlinger's buffer after queue() returns.
class Primary {
    static constexpr int freeSlot = -1;
    static constexpr size_t half = K10A_BYTES / 8;
    std::mutex lock, producer;
    std::condition_variable wake;
    std::thread worker;
    int pending = freeSlot, busy = freeSlot;
    int fd = -1;
    bool stopping = false;
    uint32_t* dst = nullptr;
    uint32_t* stage = nullptr;
    unsigned submitted = 0, replaced = 0, posted = 0, waitErrors = 0, late = 0;
    uint64_t slowest = 0;
    int64_t least = INT64_MAX;

    static uint64_t now() {
        timespec t{};
        clock_gettime(CLOCK_MONOTONIC, &t);
        return uint64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
    }

    bool next(k10a_window& w) {
        for (int i = 0; i < 2; ++i) {
            if (!ioctl(fd, K10A_WINDOW, &w) && w.cutoff_ns > now() + 1200000)
                return true;
        }
        ++waitErrors;
        return false;
    }

    void transfer(const uint32_t* src, const k10a_window& w) {
        size_t offset = w.lower ? half : 0;
        uint64_t begin = now();
        memcpy(dst + offset, src + offset, half * sizeof(uint32_t));
        // Make the WC stores visible to the two memory readers before
        // recording completion and handing the staging slot back.
        asm volatile("dsb st" ::: "memory");
        uint64_t end = now();
        auto slack = int64_t(w.cutoff_ns) - int64_t(end);
        if (slack <= 0) ++late;
        if (slack < least) least = slack;
        if (end - begin > slowest) slowest = end - begin;
    }

    void loop() {
        prctl(PR_SET_NAME, "K10APrimary", 0, 0, 0);
        // Normal scheduling, matching the priority of UI display work.
        // Never request realtime scheduling or change another thread.
        if (getpriority(PRIO_PROCESS, 0) > -8)
            setpriority(PRIO_PROCESS, 0, -8);
        std::unique_lock guard(lock);
        while (!stopping) {
            wake.wait(guard, [this] { return stopping || pending != freeSlot; });
            if (stopping) break;
            guard.unlock();
            k10a_window w{};
            bool upper = next(w);
            guard.lock();
            if (stopping) break;
            busy = pending;
            pending = freeSlot;
            auto src = stage + size_t(busy) * 2 * half;
            guard.unlock();
            if (upper) {
                transfer(src, w);
                w.lower = 1;
                if (next(w)) {
                    transfer(src, w);
                } else {
                    // A failed hardware wait must not leave a half-frame.
                    memcpy(dst + half, src + half, half * sizeof(uint32_t));
                }
            } else {
                memcpy(dst, src, K10A_BYTES);
            }
            guard.lock();
            busy = freeSlot;
            if (!(++posted % 60)) {
                ALOGI("K10A primary submitted=%u shown=%u replaced=%u waits_failed=%u "
                      "late=%u max_copy_us=%u min_slack_us=%lld",
                      submitted, posted, replaced, waitErrors, late,
                      unsigned(slowest / 1000), static_cast<long long>(least / 1000));
                slowest = 0;
                least = INT64_MAX;
            }
        }
    }

public:
    bool start(int display) {
        void* mem = mmap(nullptr, size_t(K10A_COUNT) * K10A_BYTES, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
        if (mem == MAP_FAILED) return false;
        fd = display;
        stage = static_cast<uint32_t*>(mem);
        return true;
    }
    int queue(const uint32_t* pixels, uint32_t* screen) {
        std::lock_guard serial(producer);
        std::unique_lock guard(lock);
        if (!stage || !screen || stopping) return -EINVAL;
        if (!dst) {
            dst = screen;
            worker = std::thread(&Primary::loop, this);
        }
        if (screen != dst) return -EINVAL;
        int idx = 0;
        while (idx == pending || idx == busy) ++idx;
        guard.unlock();
        k10aCopy(stage + size_t(idx) * 2 * half, pixels);
        guard.lock();
        ++submitted;
        if (pending != freeSlot) ++replaced;
        pending = idx;
        wake.notify_one();
        return 0;
    }

    ~Primary() {
        if (worker.joinable()) {
            {
                std::lock_guard guard(lock);
                stopping = true;
                wake.notify_one();
            }
            worker.join();
        }
        if (stage) munmap(stage, size_t(K10A_COUNT) * K10A_BYTES);
    }
};
} // namespace chopin
