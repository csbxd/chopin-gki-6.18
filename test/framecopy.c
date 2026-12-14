// SPDX-License-Identifier: MIT
// Isolate application-to-composer copy cost without opening the real display.
#define _GNU_SOURCE
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <linux/dma-heap.h>
#include <linux/dma-buf.h>
#include <sys/mman.h>
#include <unistd.h>
#include <time.h>

#define WIDTH 1080u
#define HEIGHT 2400u
#define STRIDE 1088u
#define CHECK(x) do { if (!(x)) {perror(#x);exit(1);} } while(0)
static double tick(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return 1000.0*t.tv_sec + 1e-6*t.tv_nsec;
}
static void access_cpu(int fd, uint64_t flags)
{
    struct dma_buf_sync op = { .flags=flags };
    CHECK(!ioctl(fd,DMA_BUF_IOCTL_SYNC,&op));
}
static void profile(const char *heap)
{
    size_t bytes=HEIGHT*STRIDE*sizeof(uint32_t);
    int fd=open(heap,O_RDONLY|O_CLOEXEC);
    CHECK(fd>=0);
    struct dma_heap_allocation_data alloc={.len=bytes,.fd_flags=O_RDWR|O_CLOEXEC};
    CHECK(ioctl(fd,DMA_HEAP_IOCTL_ALLOC,&alloc)==0);
    close(fd);
    uint32_t *dst=mmap(NULL,bytes,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
    uint32_t *src=mmap(NULL,bytes,PROT_READ|PROT_WRITE,MAP_SHARED,alloc.fd,0);
    CHECK(dst!=MAP_FAILED && src!=MAP_FAILED);
    memset(dst,0,bytes);
    access_cpu(alloc.fd,DMA_BUF_SYNC_WRITE|DMA_BUF_SYNC_START);
    for (unsigned j=0;j<WIDTH*HEIGHT;++j) src[(j/WIDTH)*STRIDE+j%WIDTH]=0x12345678^j;
    access_cpu(alloc.fd,DMA_BUF_SYNC_WRITE|DMA_BUF_SYNC_END);
    for (int flip=0;flip<=1;flip++) {
        printf("%s swap=%d",heap,flip);
        for (int n=0;n<6;n++) {
            double t=tick();
            access_cpu(alloc.fd,DMA_BUF_SYNC_READ|DMA_BUF_SYNC_START);
            for (unsigned y=0;y<HEIGHT;y++) {
                if (!flip) {
                    memcpy(dst+WIDTH*y,src+STRIDE*y,WIDTH*4);
                    continue;
                }
                for (unsigned x=0;x<WIDTH;x++) {
                    uint32_t v=src[STRIDE*y+x];
                    dst[WIDTH*y+x]=(v&0xff00ff00u)|((v&255)<<16)|((v>>16)&255);
                }
            }
            access_cpu(alloc.fd,DMA_BUF_SYNC_READ|DMA_BUF_SYNC_END);
            double end=tick();
            for (unsigned j=0;j<WIDTH*HEIGHT;j++) {
                uint32_t v=0x12345678^j;
                CHECK(dst[j]==(flip?((v&0xff00ff00u)|((v&255)<<16)|((v>>16)&255)):v));
            }
            printf(" %.2f",end-t);
        }
        puts("");
    }
    munmap(src,bytes);munmap(dst,bytes);close(alloc.fd);
}
int main(void)
{
    setbuf(stdout,NULL);
    profile("/dev/dma_heap/system-uncached");
    profile("/dev/dma_heap/system");
    return 0;
}
