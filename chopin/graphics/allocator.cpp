// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "ChopinAllocator"
#include "hal.h"
#include <android/hardware/graphics/allocator/4.0/IAllocator.h>
#include <fcntl.h>
#include <hidl/HidlTransportSupport.h>
#include <hwbinder/IPCThreadState.h>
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
        // The shipping camera service also allocates intermediate images
        // without CAMERA_OUTPUT. Give it the same descriptor convention,
        // without changing the actual layout or any protected usage rule.
        const auto* thread = android::hardware::IPCThreadState::selfOrNull();
        const bool internal = thread && thread->getCallingUid() == 1047 && !cameraBuffer(w.desc);
        if (internal) w.version = 2;
        const bool camera = cameraBuffer(w.desc) || internal;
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
            native_handle_t* h = native_handle_create(camera ? 2 : 1, camera ? cameraInts : wireInts);
            if (!h) {
                close(alloc.fd);
                ok = false;
                break;
            }
            h->data[0] = alloc.fd;
            if (camera) {
                h->data[1] = fcntl(alloc.fd, F_DUPFD_CLOEXEC, 0);
                if (h->data[1] < 0) {
                    close(alloc.fd);
                    native_handle_delete(h);
                    ok = false;
                    break;
                }
                const auto p = cameraPrefix(w.desc, l);
                memcpy(h->data + 2, &p, sizeof(p));
            }
            handles[i].setTo(h, true);
            struct stat st{};
            if (fstat(alloc.fd, &st) || !st.st_ino || st.st_size != l.total) {
                ok = false;
                break;
            }
            w.id = st.st_ino;
            memcpy(h->data + h->numFds + h->numInts - wireInts, &w, sizeof(w));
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
