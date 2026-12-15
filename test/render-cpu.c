// SPDX-License-Identifier: Apache-2.0
// Same short single-thread workload for both kernels. No frequency changes.
#define _GNU_SOURCE
#include <errno.h>
#include <linux/perf_event.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static uint64_t ns(clockid_t clock) {
    struct timespec t;
    clock_gettime(clock,&t);
    return (uint64_t)t.tv_sec*1000000000 + t.tv_nsec;
}

static int self_counter(void) {
    struct perf_event_attr ev={};
    ev.type=PERF_TYPE_HARDWARE;
    ev.size=sizeof(ev);
    ev.config=PERF_COUNT_HW_CPU_CYCLES;
    ev.disabled=1;
    ev.exclude_kernel=1;
    ev.exclude_hv=1;
    return syscall(__NR_perf_event_open,&ev,0,-1,-1,PERF_FLAG_FD_CLOEXEC);
}

static uint32_t src[1024*1024],dst[1024*1024];
static volatile uint64_t sink;

static void run(int cpu,int round,int counter) {
    uint64_t x=0,cycles=0,steps=0,bytes=0;
    int pmu=counter>=0 && !ioctl(counter,PERF_EVENT_IOC_RESET,0) &&
            !ioctl(counter,PERF_EVENT_IOC_ENABLE,0);
    uint64_t start=ns(CLOCK_THREAD_CPUTIME_ID);
    do {
        for (int j=0;j<4096;j++) {
            __asm__ volatile(".rept 128\n\tadd %0,%0,#1\n\t.endr\n" : "+r"(x));
        }
        steps+=128*4096;
    } while (ns(CLOCK_THREAD_CPUTIME_ID)-start<50000000);
    uint64_t elapsed=ns(CLOCK_THREAD_CPUTIME_ID)-start;
    if (pmu && (ioctl(counter,PERF_EVENT_IOC_DISABLE,0) ||
            read(counter,&cycles,sizeof(cycles))!=(int)sizeof(cycles))) cycles=0;
    if (x!=steps) _exit(3);
    sink=x;
    start=ns(CLOCK_THREAD_CPUTIME_ID);
    do {
        memcpy(dst,src,sizeof(src));
        __asm__ volatile("" : : "r"(dst) : "memory");
        bytes+=sizeof(src);
    } while (ns(CLOCK_THREAD_CPUTIME_ID)-start<30000000);
    uint64_t copy=ns(CLOCK_THREAD_CPUTIME_ID)-start;
    sink=dst[round];
    printf("cpu=%d round=%d cycles_per_us=%.1f adds_per_us=%.1f copy_MB_s=%.1f\n",
           cpu,round,1000.*cycles/elapsed,1000.*steps/elapsed,1000.*bytes/copy);
}

int main(void) {
    const int ids[]={0,4,7};
    for (size_t i=0;i<sizeof(src)/sizeof(*src);i++) src[i]=i*0xe0ac47u;
    for (size_t n=0;n<3;n++) {
        cpu_set_t allowed;
        CPU_ZERO(&allowed);
        CPU_SET(ids[n],&allowed);
        if (sched_setaffinity(0,sizeof(allowed),&allowed)) {
            fprintf(stderr,"cannot run on cpu %d (%d)\n",ids[n],errno);
            return 2;
        }
        int fd=self_counter();
        for (int j=0;j<4;j++) run(ids[n],j,fd);
        if (fd>=0) close(fd);
    }
    return 0;
}
