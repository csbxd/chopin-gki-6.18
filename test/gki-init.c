// SPDX-License-Identifier: GPL-2.0-only
// QEMU without any attached disks. Exercise the same first-stage driver list.
#define _GNU_SOURCE
#include <stdio.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

static void require(int ok, const char *message)
{
    if (ok) return;
    perror(message);
    puts("GKI_TEST_FAILED");
    reboot(RB_POWER_OFF);
    _exit(1);
}
static void load(const char *module)
{
    int fd=open(module,O_RDONLY|O_CLOEXEC);
    require(fd>=0,module);
    require(syscall(SYS_finit_module,fd,"",0)==0,module);
    close(fd);
    printf("MODULE_OK %s\n",module);
}

static void zram_probe(void)
{
    // No data device is attached to this QEMU instance. This is volatile RAM.
    FILE *dev = fopen("/sys/block/zram0/dev", "re");
    unsigned major_no, minor_no;
    require(dev && fscanf(dev,"%u:%u",&major_no,&minor_no)==2,"zram device");
    fclose(dev);
    int cfg=open("/sys/block/zram0/disksize",O_WRONLY|O_CLOEXEC);
    require(cfg>=0 && write(cfg,"8388608\n",8)==8,"set zram size");
    close(cfg);
    require(mknod("/dev/chopin-ram",0600|S_IFBLK,makedev(major_no,minor_no))==0,"zram node");
    int fd=open("/dev/chopin-ram",O_RDWR|O_CLOEXEC);
    require(fd>=0,"zram");
    unsigned char buf[4096];
    for (int i=0; i<1024; ++i) {
        for (int j=0; j<4096; ++j) buf[j]=(unsigned char)(i*23+j%29);
        require(write(fd,buf,sizeof(buf))==sizeof(buf),"zram write");
    }
    require(fsync(fd)==0,"zram sync");
    require(close(fd)==0,"close");
    fd=open("/dev/chopin-ram",O_RDONLY|O_CLOEXEC);
    require(fd>=0,"reopen");
    for (int i=1023; i>=0; --i) {
        require(pread(fd,buf,sizeof(buf),i*4096)==sizeof(buf),"zram read");
        for (int j=0; j<4096; ++j)
            require(buf[j]==(unsigned char)(i*23+j%29),"zram mismatch");
    }
    close(fd);
    dev=fopen("/sys/block/zram0/mm_stat","re");
    unsigned long original,compressed;
    require(dev && fscanf(dev,"%lu %lu",&original,&compressed)==2,"mm_stat");
    require(original==4194304 && compressed>0 && compressed<original,"zram compression");
    fclose(dev);
    printf("ZRAM_PASS written=%lu compressed=%lu\n",original,compressed);
}

int main(void)
{
    if (getpid()!=1) return 2;
    if (mount("devtmpfs","/dev","devtmpfs",0,NULL)) return 3;
    int console=open("/dev/console",O_RDWR);
    if (console<0) return 4;
    dup2(console,1); dup2(console,2);
    setbuf(stdout,NULL);
    require(!mount("proc","/proc","proc",0,NULL),"proc");
    require(!mount("sysfs","/sys","sysfs",0,NULL),"sys");
    require(!access("/sys/firmware/devicetree/base",F_OK),"DT");
    require(!chdir("/lib/modules"),"modules");
    if (!access("/storage-only",F_OK)) {
        load("zsmalloc.ko");
        load("zram.ko");
        zram_probe();
        puts("GKI_TEST_PASSED");
        reboot(RB_POWER_OFF);
        return 0;
    }
    FILE *in=fopen("modules.load","re");
    require(in!=NULL,"modules.load");
    char name[128];
    while (fgets(name,sizeof(name),in)) {
        name[strcspn(name,"\n")]=0;
        // Only board-neutral insertions on QEMU. No MTK connectivity hardware.
        if (strncmp(name,"chopin-",7) && strcmp(name,"clk-chopin.ko") &&
            strcmp(name,"8021q.ko") && strcmp(name,"zsmalloc.ko") && strcmp(name,"zram.ko"))
            continue;
        load(name);
    }
    fclose(in);
    load("/dummy_hcd.ko");
    require(!access("/sys/class/udc/dummy_udc.0",F_OK),"dummy UDC");
    require(!access("/sys/block/zram0",F_OK),"zram");
    zram_probe();
    require(access("/sys/firmware/chopin_session",F_OK)!=0,"board guard on generic DT");
    pid_t child=fork();
    require(child>=0,"fork");
    if (!child) {
        execl("/ipc-scope","ipc-scope","--both",NULL);
        _exit(2);
    }
    int status;
    require(waitpid(child,&status,0)==child,"waitpid");
    if (status) {
        printf("ipc-scope status=%d\n", status);
        reboot(RB_POWER_OFF);
        return 1;
    }
    puts("GKI_TEST_PASSED");
    reboot(RB_POWER_OFF);
    return 0;
}
