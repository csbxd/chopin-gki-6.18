// SPDX-License-Identifier: MIT
// Allocate our own CPU-accessible linear image. No system gralloc import.
#include <ui/GraphicBuffer.h>
#include <sys/mman.h>
#include <unistd.h>

extern "C" AHardwareBuffer *linear_buffer(uint32_t width, uint32_t height, uint32_t stride,
                                         uint64_t usage, void **data, native_handle_t **handle) {
    const size_t len = (size_t)stride * height * 4;
    int fd = memfd_create("linear-buffer-test", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, len)) return nullptr;
    *data = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (*data == MAP_FAILED) return nullptr;
    *handle = native_handle_create(1, 0);
    if (!*handle) return nullptr;
    (*handle)->data[0] = fd;
    using android::GraphicBuffer;
    auto gb = android::sp<GraphicBuffer>::make(*handle, GraphicBuffer::WRAP_HANDLE,
        width, height, 1, 1u, usage, stride);
    auto b = gb->toAHardwareBuffer();
    AHardwareBuffer_acquire(b);
    return b;
}

extern "C" void release_linear(void *data, native_handle_t *handle, size_t len) {
    munmap(data, len);
    native_handle_close(handle);
    native_handle_delete(handle);
}
