// SPDX-License-Identifier: Apache-2.0
// Standalone import/producer/consumer test. Do not register a HAL service.
#define CHOPIN_GRAPHICS_TEST
#include "allocator.cpp"
#undef LOG_TAG
#include "mapper.cpp"
#include <cstdio>
#include <dirent.h>

namespace {
using namespace chopin;
void require(bool ok, int line) {
    if (!ok) {
        fprintf(stderr, "graphics check failed at line %d, errno %d\n", line, errno);
        exit(1);
    }
}
#define MUST(x) require(bool(x), __LINE__)
int fdCount() {
    auto* dir = opendir("/proc/self/fd");
    MUST(dir);
    int count = 0;
    while (readdir(dir)) ++count;
    closedir(dir);
    return count;
}
void test(Allocator& alloc, Mapper& a, Mapper& b, uint32_t w, uint32_t h, uint32_t f,
          uint64_t usage = 0x33) {
    Info d{};
    d.name = "local-layout-check";
    d.width = w;
    d.height = h;
    d.layerCount = 1;
    d.format = PixelFormat(f);
    d.usage = usage;
    d.reservedSize = 128;
    Wire wire;
    Layout l;
    MUST(describe(d, wire, l));
    Bytes descriptor;
    MUST(a.createDescriptor(d, [&](Error e, const Bytes& data) {
        MUST(e == Error::NONE);
        descriptor = data;
    }).isOk());
    void *producer = nullptr, *consumer = nullptr;
    MUST(alloc.allocate(descriptor, 1, [&](Error e, uint32_t stride, const auto& handles) {
        MUST(e == Error::NONE && stride == l.stride && handles.size() == 1);
        for (Mapper* mapper : {&a, &b}) {
            MUST(mapper->importBuffer(handles[0], [&](Error status, void* ptr) {
                MUST(status == Error::NONE && ptr);
                (mapper == &a ? producer : consumer) = ptr;
            }).isOk());
        }
    }).isOk());
    MUST(producer && consumer && producer != consumer);
    MUST(a.getTransportSize(producer, [&](Error e, uint32_t fds, uint32_t ints) {
        const bool extended = cameraBuffer(wire.desc);
        MUST(e == Error::NONE && fds == (extended ? 2u : 1u));
        MUST(ints == uint32_t(extended ? cameraInts : wireInts));
    }).isOk());
    MUST(a.validateBufferSize(producer, d, l.stride) == Error::NONE);
    MUST(a.validateBufferSize(consumer, d, l.stride) == Error::BAD_BUFFER);
    MUST(a.validateBufferSize(producer, d, l.stride + 1) == Error::BAD_VALUE);
    MUST(a.lock(producer, 0x30, {0, 0, int(w), int(h)}, {}, [&](Error e, void* ptr) {
        MUST(e == Error::NONE && ptr);
        memset(ptr, 0x62, l.pixels);
        if (l.chromaStride) {
            static_cast<uint8_t*>(ptr)[l.vOffset] = 0x99;
            static_cast<uint8_t*>(ptr)[l.uOffset] = 0x33;
        }
    }).isOk());
    auto fence = [](Error e, const auto&) { MUST(e == Error::NONE); };
    MUST(a.flushLockedBuffer(producer, fence).isOk());
    MUST(a.rereadLockedBuffer(producer) == Error::NONE);
    MUST(a.unlock(producer, fence).isOk());
    MUST(a.getReservedRegion(producer, [](Error e, void* mem, uint64_t len) {
        MUST(e == Error::NONE && mem && len == 128);
        memset(mem, 0x54, len);
    }).isOk());
    Bytes dataspace;
    MUST(!g4::encodeDataspace(common::Dataspace::SRGB, &dataspace));
    MUST(a.set(producer, g4::MetadataType_Dataspace, dataspace) == Error::NONE);
    MUST(a.freeBuffer(producer) == Error::NONE);
    MUST(b.get(consumer, g4::MetadataType_Dataspace, [&](Error e, const Bytes& data) {
        MUST(e == Error::NONE && data == dataspace);
    }).isOk());
    MUST(b.get(consumer, g4::MetadataType_PlaneLayouts, [&](Error e, const Bytes& data) {
        std::vector<common::PlaneLayout> v;
        MUST(e == Error::NONE && !g4::decodePlaneLayouts(data, &v));
        MUST(v.size() == (semiPlanar(l) ? 2 : l.chromaStride ? 3 : 1));
        MUST(v[0].strideInBytes == l.bytes * l.stride);
        if (semiPlanar(l)) {
            MUST(v[1].offsetInBytes == l.vOffset && v[1].sampleIncrementInBits == 16);
            MUST(v[1].components.size() == 2 && v[1].components[1].offsetInBits == 8);
            MUST(v[1].strideInBytes == l.chromaStride && l.uOffset == l.vOffset + 1);
        } else if (l.chromaStride) {
            MUST(v[1].offsetInBytes == l.vOffset && v[2].offsetInBytes == l.uOffset);
        }
    }).isOk());
    MUST(b.get(consumer, g4::MetadataType_Crop, [&](Error e, const Bytes& data) {
        std::vector<common::Rect> crops;
        MUST(e == Error::NONE && !g4::decodeCrop(data, &crops));
        MUST(crops.size() == (semiPlanar(l) ? 2 : l.chromaStride ? 3 : 1));
    }).isOk());
    MUST(b.getReservedRegion(consumer, [](Error e, void* mem, uint64_t len) {
        MUST(e == Error::NONE && len == 128 && static_cast<uint8_t*>(mem)[127] == 0x54);
    }).isOk());
    MUST(b.lock(consumer, 3, {}, {}, [&](Error e, void* ptr) {
        auto* bytes = static_cast<uint8_t*>(ptr);
        MUST(e == Error::NONE && bytes && bytes[0] == 0x62 && bytes[l.pixels - 1] == 0x62);
        if (l.chromaStride) MUST(bytes[l.vOffset] == 0x99 && bytes[l.uOffset] == 0x33);
    }).isOk());
    MUST(b.unlock(consumer, fence).isOk());
    MUST(b.freeBuffer(consumer) == Error::NONE);
    printf("format=%u width=%u height=%u stride=%u chroma=%u ok\n", f, w, h, l.stride, l.chromaStride);
}
} // namespace

int main() {
    using namespace chopin;
    android::sp<Allocator> alloc = new Allocator();
    android::sp<Mapper> a = new Mapper(), b = new Mapper();
    int before = fdCount();
    test(*alloc, *a, *b, 1080, 2400, RGBA);
    test(*alloc, *a, *b, 1920, 1080, YV12);
    test(*alloc, *a, *b, 1280, 720, YUV420);
    test(*alloc, *a, *b, 1080, 2400, RGB10);
    test(*alloc, *a, *b, 123456, 1, BLOB);
    test(*alloc, *a, *b, 640, 480, YUV420, 0x20003);
    test(*alloc, *a, *b, 642, 482, YUV420, 0x20003);
    test(*alloc, *a, *b, 640, 480, NV21, 0x20003);
    test(*alloc, *a, *b, 1280, 720, FLEX, 0x20100);
    test(*alloc, *a, *b, 1920, 1080, YV12, 0x20003);
    test(*alloc, *a, *b, 1048576, 1, BLOB, 0x20003);
    int after = fdCount();
    printf("open_fd_change=%d\n", after - before);
    MUST(before == after);
    return 0;
}
