// SPDX-License-Identifier: Apache-2.0
#include "../chopin/graphics/layout.h"
#include <cassert>
#include <initializer_list>
#include <cstdio>

int main() {
    using namespace chopin;
    Layout l;
    assert(layout({1080, 2400, RGBA, 0, 0}, l));
    assert(l.stride == 1088 && l.rows == 2400 && l.pixels == 1088 * 2400 * 4);
    assert(layout({1920, 1080, YV12, 4, 0x933}, l));
    assert(l.stride == 1920 && l.vOffset == 1920 * 1080 &&
           l.uOffset == 1920 * 1080 * 5 / 4 && l.pixels == 1920 * 1080 * 3 / 2);
    assert(layout({1280, 720, YUV420, 0, 0}, l) && l.chromaStride == 640);
    assert(layout({640, 480, FLEX, 0, 0x20000}, l) && l.chromaStride == 320);
    assert(layout({4800000, 1, BLOB, 0, 0}, l) && l.stride == 4800000);
    assert(!layout({1080, 2400, RGBA, 0, protectedUsage}, l));
    assert(!layout({1080, 2400, RGBA, maxReserved + 1, 0}, l));
    for (auto s : {0u, 1u, 2u, 1918u, 32768u, UINT32_MAX}) {
        assert(!layout({s, 1, YV12, 0, 0}, l));
        assert(!layout({s, 2, BLOB, 0, 0}, l));
        assert(!layout({s, UINT32_MAX, FP16, 0, 0}, l));
    }
    for (unsigned w = 2; w <= 4096; w += 2) {
        assert(layout({w, 2160, YV12, 17, 0}, l));
        assert(l.uOffset + 1080 * l.chromaStride == l.pixels &&
               l.vOffset == l.stride * 2160 && l.chromaStride % 16 == 0);
        assert(l.pixels <= l.metaOffset && l.total == l.metaOffset + 2 * page);
    }
    puts("Linear and planar layout bounds passed");
}
