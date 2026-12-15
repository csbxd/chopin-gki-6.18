// SPDX-License-Identifier: Apache-2.0
// AArch64 fixture. Real CPU maps and GPU wait fds, synthetic timing device.
#include <array>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>
#include "../chopin/chopin-present.h"

static unsigned issued,completed;
static std::atomic<unsigned> begins=0,ends=0,bands=0;
static int done[K10A_FENCE_DEPTH];
static uint32_t* screen;
static int fixtureOpen(const char*,int) {
    return eventfd(0,EFD_CLOEXEC);
}
static int fixtureIoctl(int,unsigned long op,void* arg) {
    if (op==K10A_CAPS) {
        *static_cast<k10a_caps*>(arg)={K10A_VERSION,8333333,K10A_STRIDE,0};
    } else if (op==K10A_NEW_FRAME) {
        assert(issued-completed<K10A_FENCE_DEPTH);
        assert(begins.load()==issued+1);
        int fd=eventfd(0,EFD_CLOEXEC);
        assert(fd>=0);
        done[issued%K10A_FENCE_DEPTH]=dup(fd);
        *static_cast<k10a_frame*>(arg)={++issued,fd};
    } else if (op==K10A_COMPLETE) {
        const auto result=*static_cast<k10a_frame*>(arg);
        assert(ends.load()==completed+1);
        assert(result.id==completed+1 && !result.result);
        uint32_t expected=0xff460000u|result.id;
        for (unsigned i=0;i<K10A_BYTES/4;i+=53) assert(screen[i]==expected);
        assert(screen[K10A_BYTES/4-1]==expected);
        int fd=done[completed++%K10A_FENCE_DEPTH];
        assert(!eventfd_write(fd,1));
        close(fd);
    } else if (op==K10A_BAND) {
        timespec t{};
        clock_gettime(CLOCK_MONOTONIC,&t);
        auto* window=static_cast<k10a_band*>(arg);
        auto n=bands++;
        assert(window->index==n%K10A_BANDS);
        if (window->index==0) window->sequence=n/K10A_BANDS;
        else assert(window->sequence==n/K10A_BANDS);
        window->cutoff_ns=uint64_t(t.tv_sec)*1000000000+t.tv_nsec+100000000;
    } else {
        assert(op==DMA_BUF_IOCTL_SYNC);
        if (static_cast<dma_buf_sync*>(arg)->flags & DMA_BUF_SYNC_END) ++ends;
        else ++begins;
    }
    return 0;
}
#define open fixtureOpen
#define ioctl fixtureIoctl
#define ALOGI(...) printf(__VA_ARGS__)
#define ALOGE(...) fprintf(stderr,__VA_ARGS__)
#include "../chopin/graphics/async-primary.h"
#undef open
#undef ioctl

static int fds() {
    DIR* d=opendir("/proc/self/fd");
    assert(d);
    int n=0;
    while (readdir(d)) ++n;
    closedir(d);
    return n;
}

int main() {
    using namespace chopin;
    int before=fds();
    std::vector<uint32_t> dst(K10A_BYTES/4+2,0x5811aa77);
    screen=dst.data()+1;
    {
        AsyncPrimary display;
        assert(display.start());
        for (unsigned batch=0;batch<3;batch++) {
            std::array<int,4> signals{},release{};
            for (int& s:signals) s=eventfd(0,EFD_CLOEXEC);
            std::thread gpu([&signals]{
                usleep(12000);
                for (int i=3;i>=0;i--) assert(!eventfd_write(signals[i],1));
            });
            for (unsigned i=0;i<4;i++) {
                Wire w{Wire::tag,1,{1080,2400,RGBA,0,0x900},0,{}};
                Layout l;
                assert(layout(w.desc,l));
                int buf=memfd_create("frame",MFD_CLOEXEC);
                assert(buf>=0 && !ftruncate(buf,l.total));
                struct stat st{};
                assert(!fstat(buf,&st));
                w.id=st.st_ino;
                uint32_t* p=static_cast<uint32_t*>(mmap(nullptr,K10A_BYTES,PROT_WRITE,MAP_SHARED,buf,0));
                assert(p!=MAP_FAILED);
                uint32_t value=0xff000046u|((issued+1)<<16);
                std::fill(p,p+K10A_BYTES/4,value);
                munmap(p,K10A_BYTES);
                auto* h=static_cast<native_handle_t*>(calloc(1,sizeof(native_handle_t)+sizeof(w)+4));
                assert(h);
                h->version=sizeof(*h);h->numFds=1;h->numInts=wireInts;
                h->data[0]=buf;memcpy(h->data+1,&w,sizeof(w));
                int acquire=dup(signals[i]);
                K10AClient job{h,acquire,-1};
                assert(!display.submit(job,screen) && job.present>=0);
                release[i]=job.present;
                free(h);close(buf);close(acquire);
            }
            gpu.join();
            for (int s:signals) close(s);
            for (int fd:release) {
                pollfd item{fd,POLLIN,0};
                assert(poll(&item,1,1000)==1);
                close(fd);
            }
        }
    }
    assert(issued==12 && completed==12);
    assert(begins==12 && ends==12 && bands==12*K10A_BANDS);
    assert(dst.front()==0x5811aa77 && dst.back()==dst.front());
    assert(before==fds());
    puts("Async scanout: 12 ordered completions, reverse acquires, closed originals, zero fd drift");
}
