// SPDX-License-Identifier: GPL-2.0-only
// Inspect registration metadata only. Do not enable any sensor.
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>
struct packet { uint8_t type, pad[3], data[164]; };
struct info { uint8_t type, pad[3]; uint32_t gain; char name[16],vendor[16]; };
int main(void)
{
    int fd=open("/dev/hf_manager",O_RDONLY|O_CLOEXEC);
    if (fd<0) return 2;
    int types[]={1,2,3,4,5,8,9,10,11,14,15,16,17,18,19,20,22,25,27,35,
                 77,78,80,81,82,84,90,91,118};
    for (unsigned i=0;i<sizeof(types)/sizeof(types[0]);i++) {
        struct packet query={.type=types[i]};
        if (ioctl(fd,_IOWR('a',1,struct packet),&query) || !query.data[0]) continue;
        if (ioctl(fd,_IOWR('a',6,struct packet),&query)) continue;
        struct info out;
        __builtin_memcpy(&out,query.data,sizeof(out));
        printf("type=%u gain=%u name=%.16s vendor=%.16s\n",out.type,out.gain,out.name,out.vendor);
    }
    close(fd);
    return 0;
}
