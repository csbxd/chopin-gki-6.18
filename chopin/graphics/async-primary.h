// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "hwc-wire.h"
#include "scan-copy.h"
#include "wire.h"
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <mutex>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <thread>
#include <time.h>
#include <unistd.h>

namespace chopin {
class AsyncPrimary {
    static constexpr size_t halfPixels = K10A_BYTES / 8;
    static_assert(halfPixels % 16 == 0);
    struct Task {
        int source = -1;
        bool reading = false;
        uint64_t id = 0, enqueued = 0, waited = 0;
        uint32_t* screen = nullptr;
        k10a_frame signal{};
    };
    struct ReadMap {
        uint64_t id = 0;
        const uint32_t* data = nullptr;
        void clear() {
            if (data) munmap(const_cast<uint32_t*>(data), K10A_BYTES);
            data = nullptr;
            id = 0;
        }
    };
    int fd = -1;
    std::mutex lock, producer;
    std::condition_variable wake;
    std::thread worker;
    Task queue[K10A_FENCE_DEPTH]{};
    ReadMap maps[K10A_FENCE_DEPTH]{};
    uint32_t replaceMap = 0;
    uint64_t head = 0, tail = 0;
    bool stopping = false, failed = false;
    unsigned late = 0, waitErrors = 0, errors = 0, mapCount = 0;
    uint64_t slowest = 0, maxWait = 0, longestQueue = 0;
    int64_t least = INT64_MAX;

    static uint64_t now() {
        timespec t{};
        clock_gettime(CLOCK_MONOTONIC, &t);
        return uint64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
    }

    static bool destroy(Task& t) {
        bool ok = true;
        if (t.reading) {
            dma_buf_sync end{DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ};
            ok = !TEMP_FAILURE_RETRY(ioctl(t.source, DMA_BUF_IOCTL_SYNC, &end));
            t.reading = false;
        }
        if (t.source >= 0) close(t.source);
        t.source = -1;
        return ok;
    }

    static bool readable(int input) {
        pollfd item{input, POLLIN, 0};
        return TEMP_FAILURE_RETRY(poll(&item, 1, 300)) == 1 &&
               (item.revents & POLLIN) && !(item.revents & (POLLERR | POLLNVAL));
    }

    static int prepare(const K10AClient& frame, Task& task) {
        // After HWC returns a present fence the producer may submit another
        // write of this DMA-BUF. Beginning CPU access then could wait for a
        // future write which itself needs our unsignalled fence. Resolve both
        // the original GPU fence and the current implicit reservation first.
        const uint64_t start = now();
        if ((frame.acquire >= 0 && !readable(frame.acquire)) || !readable(task.source))
            return -ETIMEDOUT;
        dma_buf_sync op{DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
        if (TEMP_FAILURE_RETRY(ioctl(task.source, DMA_BUF_IOCTL_SYNC, &op))) return -errno;
        task.reading = true;
        task.waited = now() - start;
        return 0;
    }

    bool window(k10a_window& w) {
        for (int i = 0; i < 2; i++) {
            if (!ioctl(fd, K10A_WINDOW, &w) && w.cutoff_ns > now() + 1150000)
                return true;
        }
        ++waitErrors;
        return false;
    }

    void copy(uint32_t* screen, const uint32_t* src, const k10a_window& w) {
        const size_t offset = w.lower ? halfPixels : 0;
        const uint64_t start = now();
        k10aCopy(screen + offset, src + offset, halfPixels);
        asm volatile("dsb st" ::: "memory");
        const uint64_t end = now();
        const int64_t slack = int64_t(w.cutoff_ns) - int64_t(end);
        if (slack < least) least = slack;
        if (slack <= 0) ++late;
        if (end - start > slowest) slowest = end - start;
    }

    const uint32_t* mapping(const Task& task) {
        // Keeping the mapping alive pins the DMA-BUF inode until eviction.
        // Synchronization around each CPU read is still mandatory on reuse.
        for (const auto& m : maps)
            if (m.id == task.id && m.data) return m.data;
        void* ptr = mmap(nullptr, K10A_BYTES, PROT_READ, MAP_SHARED, task.source, 0);
        if (ptr == MAP_FAILED) return nullptr;
        ReadMap& m = maps[replaceMap++ % K10A_FENCE_DEPTH];
        m.clear();
        m.id = task.id;
        m.data = static_cast<const uint32_t*>(ptr);
        ++mapCount;
        return m.data;
    }

    bool transfer(const Task& task) {
        const uint64_t start = now();
        if (start - task.enqueued > longestQueue) longestQueue = start - task.enqueued;
        if (!task.reading) return false;
        const auto* src = mapping(task);
        if (!src) return false;
        if (task.waited > maxWait) maxWait = task.waited;
        k10a_window w{};
        if (window(w)) {
            copy(task.screen, src, w);
            w.lower = 1;
            if (window(w)) {
                copy(task.screen, src, w);
            } else {
                k10aCopy(task.screen + halfPixels, src + halfPixels, halfPixels);
            }
        } else {
            k10aCopy(task.screen, src);
        }
        asm volatile("dsb st" ::: "memory");
        return true;
    }

    void loop() {
        prctl(PR_SET_NAME, "K10ACopy", 0, 0, 0);
        if (getpriority(PRIO_PROCESS, 0) > -8) setpriority(PRIO_PROCESS, 0, -8);
        std::unique_lock guard(lock);
        while (true) {
            wake.wait(guard, [this]{return stopping || tail != head;});
            if (stopping && head == tail) break;
            Task& t = queue[head % K10A_FENCE_DEPTH];
            guard.unlock();
            bool ok = transfer(t);
            ok = destroy(t) && ok;
            if (!ok) {
                ++errors;
                ALOGE("K10A client copy failed: %d", errno);
            }
            t.signal.result = ok ? 0 : -EIO;
            guard.lock();
            if (ioctl(fd, K10A_COMPLETE, &t.signal)) {
                failed = true;
                close(fd); // cancels this and all later fences in order
                fd = -1;
                ++head;
                wake.notify_all();
                break;
            }
            ++head;
            if (!(head % 60)) {
                ALOGI("K10A primary submitted=%llu shown=%llu replaced=0 waits_failed=%u "
                      "late=%u max_copy_us=%u min_slack_us=%lld errors=%u maps=%u "
                      "max_wait_us=%u queue_us=%u",
                      static_cast<unsigned long long>(tail),
                      static_cast<unsigned long long>(head - errors), waitErrors, late,
                      unsigned(slowest / 1000), static_cast<long long>(least / 1000), errors,
                      mapCount, unsigned(maxWait / 1000), unsigned(longestQueue / 1000));
                least = INT64_MAX;
                slowest = maxWait = longestQueue = 0;
            }
            wake.notify_all();
        }
    }

public:
    bool start() {
        std::lock_guard guard(lock);
        if (failed || stopping) return false;
        if (fd >= 0) return true;
        int display = open(K10A_PRESENT_NODE, O_RDWR | O_CLOEXEC);
        k10a_caps caps{};
        if (display < 0) return false;
        if (ioctl(display, K10A_CAPS, &caps) || caps.version != K10A_VERSION ||
            caps.pages || caps.stride != K10A_STRIDE) {
            close(display);
            return false;
        }
        fd = display;
        worker = std::thread(&AsyncPrimary::loop, this);
        return true;
    }

    int submit(K10AClient& frame, uint32_t* screen) {
        std::lock_guard serial(producer);
        Wire w;
        Layout l;
        struct stat st{};
        if (!screen || !readWire(frame.buffer, w, l) ||
            w.desc.width != K10A_WIDTH || w.desc.height != K10A_HEIGHT ||
            (w.desc.format != RGBA && w.desc.format != RGBX) ||
            l.stride * 4 != K10A_STRIDE || l.pixels != K10A_BYTES) return -EINVAL;
        std::unique_lock guard(lock);
        if (!wake.wait_for(guard, std::chrono::milliseconds(120),
            [this]{return tail - head < K10A_FENCE_DEPTH || failed || stopping;}))
            return -ETIMEDOUT;
        if (failed || stopping || fd < 0) return -ENODEV;
        Task& t = queue[tail % K10A_FENCE_DEPTH];
        t.source = fcntl(frame.buffer->data[0], F_DUPFD_CLOEXEC, 0);
        if (t.source < 0) return -errno;
        if (fstat(t.source, &st) || w.id != st.st_ino || st.st_size != l.total) {
            destroy(t);
            return -EINVAL;
        }
        // The copy worker must be able to complete every preceding fence
        // while this producer waits for a GPU read dependency.
        guard.unlock();
        int rc = prepare(frame, t);
        guard.lock();
        if (rc || failed || stopping) {
            destroy(t);
            return rc ? rc : -ENODEV;
        }
        if (ioctl(fd, K10A_NEW_FRAME, &t.signal)) {
            int error = errno;
            destroy(t);
            return -error;
        }
        t.enqueued = now();
        t.screen = screen;
        t.id = w.id;
        frame.present = t.signal.result;
        ++tail;
        wake.notify_one();
        return 0;
    }

    ~AsyncPrimary() {
        if (worker.joinable()) {
            {
                std::lock_guard guard(lock);
                stopping = true;
                wake.notify_all();
            }
            worker.join();
        }
        for (auto& t : queue) destroy(t);
        for (auto& m : maps) m.clear();
        if (fd >= 0) close(fd);
    }
};
} // namespace chopin
