// SPDX-License-Identifier: Apache-2.0
#include <cassert>
#include <cstdio>
#include <vector>
#include "../chopin/graphics/scan-copy.h"

int main() {
    constexpr size_t n = K10A_BYTES / 4;
    std::vector<uint32_t> a(n), b(n + 2, 0x41392381);
    for (uint32_t i = 0; i < n; ++i)
        a[i] = 0x57791d25u * i;
    k10aCopy(b.data() + 1, a.data());
    for (size_t i = 0; i < n; ++i) {
        auto p = a[i];
        assert(b[i+1] == ((p & 0xff00ff00u) | ((p & 255u) << 16) | ((p >> 16) & 255u)));
    }
    assert(b.front() == 0x41392381 && b.back() == b.front());
    printf("BGRA conversion passed for %zu pixels including stride padding\n", n);
}
