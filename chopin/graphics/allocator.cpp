// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "ChopinAllocator"
#include "hal.h"
#include <android/hardware/graphics/allocator/4.0/IAllocator.h>
#include <fcntl.h>
#include <hidl/HidlTransportSupport.h>
#include <linux/dma-heap.h>
#include <log/log.h>
#include <sys/ioctl.h>

namespace chopin {
using android::hardware::graphics::allocator::V4_0::IAllocator;

class Allocator final : public IAllocator {
public:
    Return<void> allocate(const Bytes& descriptor, uint32_t count, allocate_cb cb) override {
        Info info;
        Wire w;
        Layout l;
        if (!count || count > 64 || descriptor.size() > 4096 ||
            g4::decodeBufferDescriptorInfo(descriptor, &info)) {
            cb(Error::BAD_DESCRIPTOR, 0, {});
            return Void();
        }
        if (!describe(info, w, l)) {
            cb(Error::UNSUPPORTED, 0, {});
            return Void();
        }
        if (uint64_t(count) * l.total > (512u << 20)) {
            cb(Error::NO_RESOURCES, 0, {});
            return Void();
        }
        int heap = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
        if (heap < 0) {
            cb(Error::NO_RESOURCES, 0, {});
            return Void();
        }
        hidl_vec<hidl_handle> handles(count);
        bool ok = true;
        for (uint32_t i = 0; i < count; ++i) {
            dma_heap_allocation_data alloc{};
            alloc.len = l.total;
            alloc.fd_flags = O_RDWR | O_CLOEXEC;
            if (TEMP_FAILURE_RETRY(ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &alloc))) {
                ok = false;
                break;
            }
            native_handle_t* h = native_handle_create(1, wireInts);
            if (!h) {
                close(alloc.fd);
                ok = false;
                break;
            }
            h->data[0] = alloc.fd;
            handles[i].setTo(h, true);
            struct stat st{};
            if (fstat(alloc.fd, &st) || !st.st_ino || st.st_size != l.total) {
                ok = false;
                break;
            }
            w.id = st.st_ino;
            memcpy(h->data + 1, &w, sizeof(w));
        }
        close(heap);
        if (!ok) cb(Error::NO_RESOURCES, 0, {});
        else cb(Error::NONE, l.stride, handles);
        return Void();
    }
};
} // namespace chopin

#ifndef CHOPIN_GRAPHICS_TEST
int main() {
    android::sp<chopin::Allocator> allocator = new chopin::Allocator();
    android::hardware::configureRpcThreadpool(4, true);
    if (allocator->registerAsService() != android::OK) return 1;
    ALOGI("Chopin linear DMA-BUF allocator 4.0 registered");
    android::hardware::joinRpcThreadpool();
    return 1;
}
#endif
