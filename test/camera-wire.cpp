// SPDX-License-Identifier: Apache-2.0
// Host-only checks for the paired camera handle and descriptor lifetime.
#include "../chopin/graphics/wire.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <fcntl.h>
#include <sys/mman.h>

int main() {
    using namespace chopin;
    Wire wire{Wire::tag,1,{642,482,YUV420,128,0x20003},0,{}};
    Layout l;
    assert(layout(wire.desc,l) && semiPlanar(l));
    const auto prefix = cameraPrefix(wire.desc,l);
    alignas(8) std::array<unsigned char, sizeof(native_handle_t)+4*(2+cameraInts)> memory{};
    auto* h = reinterpret_cast<native_handle_t*>(memory.data());
    h->version = sizeof(*h);
    h->numFds = 2;
    h->numInts = cameraInts;
    h->data[0] = memfd_create("layout-test",MFD_CLOEXEC);
    assert(h->data[0] >= 0 && ftruncate(h->data[0],l.total)==0);
    h->data[1] = fcntl(h->data[0],F_DUPFD_CLOEXEC,0);
    struct stat st{};
    assert(h->data[1] >= 0 && fstat(h->data[0],&st)==0);
    wire.id=st.st_ino;
    memcpy(h->data+2,&prefix,sizeof(prefix));
    memcpy(h->data+2+cameraInts-wireInts,&wire,sizeof(wire));
    Wire read;
    Layout decoded;
    assert(readWire(h,read,decoded));
    assert(decoded.uOffset == 339329 && decoded.vOffset==339328);
    auto field=[&](size_t byte){
        uint32_t out;
        memcpy(&out,memory.data()+byte,sizeof(out));
        return out;
    };
    assert(field(28)==642 && field(32)==482 && field(36)==NV21);
    assert(field(40)==704 && field(44)==482 && field(48)==704 && field(52)==482);
    assert(field(56)==0x84420 && field(64)==0x20003 && field(72)==0x20003);
    assert(field(88)==YUV420 && field(92)==64);
    for (size_t n=20;n<96;++n) {
        memory[n]^=1;
        assert(!readWire(h,read,decoded));
        memory[n]^=1;
    }
    --h->numInts;
    assert(!readWire(h,read,decoded));
    ++h->numInts;
    Wire internal = wire;
    internal.version=2;
    internal.desc.usage=0x33;
    Layout aux;
    assert(layout(internal.desc,aux) && !semiPlanar(aux));
    const auto other=cameraPrefix(internal.desc,aux);
    memcpy(h->data+2,&other,sizeof(other));
    memcpy(h->data+2+cameraInts-wireInts,&internal,sizeof(internal));
    assert(!readWire(h,read,decoded));
    assert(!ftruncate(h->data[0],aux.total));
    assert(readWire(h,read,decoded) && decoded.chromaStride==352 && field(36)==YV12);
    internal.version=1;
    memcpy(h->data+2+cameraInts-wireInts,&internal,sizeof(internal));
    assert(!readWire(h,read,decoded));
    memcpy(h->data+2,&prefix,sizeof(prefix));
    memcpy(h->data+2+cameraInts-wireInts,&wire,sizeof(wire));
    assert(!ftruncate(h->data[0],l.total));
    assert(readWire(h,read,decoded));
    close(h->data[1]);
    assert(!readWire(h,read,decoded));
    h->data[1]=memfd_create("different",MFD_CLOEXEC);
    assert(h->data[1] >= 0 && ftruncate(h->data[1],l.total)==0);
    assert(!readWire(h,read,decoded));
    close(h->data[1]);
    h->data[1]=h->data[0];
    assert(!readWire(h,read,decoded));
    close(h->data[0]);
    puts("Camera handle fields, descriptor aliases and 76 mismatched prefix bytes checked");
}
