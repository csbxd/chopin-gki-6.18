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
    FILE *in=fopen("modules.load","re");
    require(in!=NULL,"modules.load");
    char name[128];
    while (fgets(name,sizeof(name),in)) {
        name[strcspn(name,"\n")]=0;
        load(name);
    }
    fclose(in);
    load("/dummy_hcd.ko");
    require(!access("/sys/class/udc/dummy_udc.0",F_OK),"dummy UDC");
    require(!access("/sys/block/zram0",F_OK),"zram");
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
