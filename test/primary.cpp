// SPDX-License-Identifier: Apache-2.0
// ARM64 host test for asynchronous staging and final-frame ownership.
#include "../chopin/graphics/scan-copy.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <vector>

static std::atomic<unsigned> steps = 0;
static int window(int, unsigned long cmd, struct k10a_window* req) {
    assert(cmd == K10A_WINDOW);
    unsigned n = steps++;
    assert(req->lower == (n & 1u));
    if (req->lower) assert(req->sequence == n / 2);
    usleep(1500);
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    req->sequence = (n+1)/2;
    req->cutoff_ns = uint64_t(t.tv_sec)*1000000000 + t.tv_nsec + 100000000;
    return 0;
}
#define ioctl window
#define ALOGI(...) printf(__VA_ARGS__)
#include "../chopin/graphics/primary.h"
#undef ALOGI
#undef ioctl

int main() {
    constexpr size_t n = K10A_BYTES/4;
    std::vector<uint32_t> dst(n+2, 0x2112aafb), src(n);
    {
        chopin::Primary p;
        assert(p.start(-1));
        for (unsigned frame=1; frame<=18; ++frame) {
            std::fill(src.begin(),src.end(),0xff0000a5 | (frame<<16));
            assert(!p.queue(src.data(),dst.data()+1));
            std::fill(src.begin(),src.end(),0);
        }
        usleep(150000);
    }
    assert(steps && !(steps%2) && steps<=36);
    assert(dst.front()==0x2112aafb && dst.back()==0x2112aafb);
    assert(std::all_of(dst.begin()+1,dst.end()-1,[](auto x){return x==0xffa50012;}));
    printf("Timed fallback: %u complete window pairs, final frame intact\n",steps/2);
}
