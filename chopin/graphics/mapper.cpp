// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "ChopinMapper"
#include "metadata.h"
#include <linux/dma-buf.h>
#include <memory>
#include <mutex>
#include <sync/sync.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unordered_map>

namespace chopin {

struct Buffer {
    native_handle_t* handle = nullptr;
    Wire wire{};
    Layout l{};
    Mutable* shared = nullptr;
    void* pixels = nullptr;
    std::mutex mutex;
    uint32_t locks = 0;
    bool flushing = false;

    bool sync(uint64_t op) const {
        dma_buf_sync s{op | DMA_BUF_SYNC_RW};
        return TEMP_FAILURE_RETRY(ioctl(handle->data[0], DMA_BUF_IOCTL_SYNC, &s)) == 0;
    }
    ~Buffer() {
        if (locks && !flushing) sync(DMA_BUF_SYNC_END);
        if (shared) munmap(shared, l.total - l.metaOffset);
        if (pixels) munmap(pixels, l.metaOffset);
        if (handle) {
            native_handle_close(handle);
            native_handle_delete(handle);
        }
    }
    Error import(const native_handle_t* raw) {
        if (!readWire(raw, wire, l)) return Error::BAD_BUFFER;
        handle = native_handle_clone(raw);
        if (!handle) return Error::NO_RESOURCES;
        struct stat st{};
        int fd = handle->data[0];
        if (fstat(fd, &st) || st.st_ino != wire.id || st.st_size != l.total)
            return Error::BAD_BUFFER;
        void* ptr = mmap(nullptr, l.total - l.metaOffset, PROT_READ | PROT_WRITE,
                         MAP_SHARED, fd, l.metaOffset);
        if (ptr == MAP_FAILED) return Error::NO_RESOURCES;
        shared = static_cast<Mutable*>(ptr);
        return Error::NONE;
    }
    Error begin(uint64_t use, const IMapper::Rect& region, const native_handle_t* fence) {
        if (!(use & 0xffULL) || (use & ~0x600ffULL) || region.left < 0 || region.top < 0 ||
            region.width < 0 || region.height < 0 ||
            uint64_t(region.left) + region.width > wire.desc.width ||
            uint64_t(region.top) + region.height > wire.desc.height)
            return Error::BAD_VALUE;
        if (fence && (fence->numFds < 0 || fence->numFds > 1 || fence->numInts))
            return Error::BAD_VALUE;
        if (fence && fence->numFds && sync_wait(fence->data[0], 3000))
            return Error::NO_RESOURCES;
        std::lock_guard guard(mutex);
        if (locks == UINT32_MAX) return Error::NO_RESOURCES;
        if (!pixels) {
            void* ptr = mmap(nullptr, l.metaOffset, PROT_READ | PROT_WRITE,
                             MAP_SHARED, handle->data[0], 0);
            if (ptr == MAP_FAILED) return Error::NO_RESOURCES;
            pixels = ptr;
        }
        if ((!locks || flushing) && !sync(DMA_BUF_SYNC_START)) return Error::NO_RESOURCES;
        ++locks;
        flushing = false;
        return Error::NONE;
    }
    Error end(bool flush) {
        std::lock_guard guard(mutex);
        if (!locks) return Error::BAD_BUFFER;
        if ((flush || locks == 1) && !flushing && !sync(DMA_BUF_SYNC_END))
            return Error::NO_RESOURCES;
        if (!flush) --locks;
        flushing = flush || (flushing && locks);
        return Error::NONE;
    }
    Error reread() {
        std::lock_guard guard(mutex);
        if (!locks) return Error::BAD_BUFFER;
        if (!sync(DMA_BUF_SYNC_START)) return Error::NO_RESOURCES;
        flushing = false;
        return Error::NONE;
    }
    IMapper::BufferDump dump() const {
        IMapper::BufferDump result;
        const auto& types = metadataList();
        result.metadataDump.resize(types.size());
        for (size_t i = 0; i < types.size(); i++) {
            auto& entry = result.metadataDump[i];
            entry.metadataType = types[i].metadataType;
            encode(wire, l, *shared, entry.metadataType, entry.metadata);
        }
        return result;
    }
};

class Mapper final : public IMapper {
    std::mutex mutex;
    std::unordered_map<void*, std::shared_ptr<Buffer>> buffers;
    std::shared_ptr<Buffer> find(void* h) {
        std::lock_guard guard(mutex);
        auto it = buffers.find(h);
        return it == buffers.end() ? nullptr : it->second;
    }
public:
    Return<void> createDescriptor(const Info& d, createDescriptor_cb cb) override {
        Wire w;
        Layout l;
        Bytes bytes;
        if (!describe(d, w, l)) cb(Error::UNSUPPORTED, {});
        else if (d.name.size() > 1024 || g4::encodeBufferDescriptorInfo(d, &bytes))
            cb(Error::BAD_VALUE, {});
        else cb(Error::NONE, bytes);
        return Void();
    }
    Return<void> isSupported(const Info& d, isSupported_cb cb) override {
        Wire w;
        Layout l;
        cb(Error::NONE, describe(d, w, l));
        return Void();
    }
    Return<void> importBuffer(const hidl_handle& raw, importBuffer_cb cb) override {
        auto b = std::make_shared<Buffer>();
        Error err = b->import(raw.getNativeHandle());
        if (err == Error::NONE) {
            std::lock_guard guard(mutex);
            buffers.emplace(b->handle, b);
        }
        cb(err, err == Error::NONE ? b->handle : nullptr);
        return Void();
    }
    Return<Error> freeBuffer(void* h) override {
        std::lock_guard guard(mutex);
        return buffers.erase(h) ? Error::NONE : Error::BAD_BUFFER;
    }
    Return<Error> validateBufferSize(void* h, const Info& d, uint32_t stride) override {
        auto b = find(h);
        if (!b) return Error::BAD_BUFFER;
        Wire w;
        Layout l;
        if (!describe(d, w, l) || stride != l.stride || l.stride != b->l.stride ||
            d.width != b->wire.desc.width || d.height != b->wire.desc.height ||
            l.fourcc != b->l.fourcc || d.reservedSize > b->wire.desc.reserved)
            return Error::BAD_VALUE;
        return Error::NONE;
    }
    Return<void> getTransportSize(void* h, getTransportSize_cb cb) override {
        auto b = find(h);
        if (b) cb(Error::NONE, b->handle->numFds, b->handle->numInts);
        else cb(Error::BAD_BUFFER, 0, 0);
        return Void();
    }
    Return<void> lock(void* h, uint64_t usage, const Rect& r, const hidl_handle& fence,
                      lock_cb cb) override {
        auto b = find(h);
        Error err = b ? b->begin(usage, r, fence.getNativeHandle()) : Error::BAD_BUFFER;
        cb(err, err == Error::NONE ? b->pixels : nullptr);
        return Void();
    }
    Return<void> unlock(void* h, unlock_cb cb) override {
        auto b = find(h);
        cb(b ? b->end(false) : Error::BAD_BUFFER, {});
        return Void();
    }
    Return<void> flushLockedBuffer(void* h, flushLockedBuffer_cb cb) override {
        auto b = find(h);
        cb(b ? b->end(true) : Error::BAD_BUFFER, {});
        return Void();
    }
    Return<Error> rereadLockedBuffer(void* h) override {
        auto b = find(h);
        return b ? b->reread() : Error::BAD_BUFFER;
    }
    Return<void> get(void* h, const Type& t, get_cb cb) override {
        auto b = find(h);
        Bytes out;
        Error err = b ? encode(b->wire, b->l, *b->shared, t, out) : Error::BAD_BUFFER;
        cb(err, out);
        return Void();
    }
    Return<Error> set(void* h, const Type& t, const Bytes& value) override {
        auto b = find(h);
        return b ? update(*b->shared, t, value) : Error::BAD_BUFFER;
    }
    Return<void> getFromBufferDescriptorInfo(const Info& d, const Type& t,
                                             getFromBufferDescriptorInfo_cb cb) override {
        Wire w;
        Layout l;
        Bytes out;
        auto err = describe(d, w, l) ? encode(w, l, {}, t, out) : Error::BAD_VALUE;
        cb(err, out);
        return Void();
    }
    Return<void> listSupportedMetadataTypes(listSupportedMetadataTypes_cb cb) override {
        cb(Error::NONE, metadataList());
        return Void();
    }
    Return<void> dumpBuffer(void* h, dumpBuffer_cb cb) override {
        auto b = find(h);
        if (b) cb(Error::NONE, b->dump());
        else cb(Error::BAD_BUFFER, {});
        return Void();
    }
    Return<void> dumpBuffers(dumpBuffers_cb cb) override {
        std::vector<std::shared_ptr<Buffer>> refs;
        {
            std::lock_guard guard(mutex);
            for (const auto& item : buffers) refs.push_back(item.second);
        }
        hidl_vec<BufferDump> out(refs.size());
        for (size_t i = 0; i < refs.size(); i++) out[i] = refs[i]->dump();
        cb(Error::NONE, out);
        return Void();
    }
    Return<void> getReservedRegion(void* h, getReservedRegion_cb cb) override {
        auto b = find(h);
        if (!b) cb(Error::BAD_BUFFER, nullptr, 0);
        else {
            uint32_t size = b->wire.desc.reserved;
            cb(Error::NONE, size ? reinterpret_cast<uint8_t*>(b->shared) + page : nullptr, size);
        }
        return Void();
    }
};
} // namespace chopin

extern "C" __attribute__((visibility("default"))) chopin::IMapper* HIDL_FETCH_IMapper(const char*) {
    return new chopin::Mapper();
}
