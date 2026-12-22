// SPDX-License-Identifier: Apache-2.0
// On-device equivalent of the supervised handoff. No partition flashing.
#define _GNU_SOURCE
#include "guard.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MISC "/dev/block/by-name/misc"
#define SESSION "/sys/firmware/chopin_session"
#define SNAPSHOTS "/metadata/ota/snapshots"
#define HAL "android.hardware.boot.IBootControl/default"

struct partition { const char *path; const char *digest; uint64_t length; };
// The builder generates this table from the verified local slot archives.
#include "pair.h"
_Static_assert(sizeof(pair)/sizeof(pair[0])==12,"incomplete boot pair");

static int uptime_s(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_BOOTTIME,&now)) return INT_MAX;
    return (int)now.tv_sec;
}

static void note(const char *message)
{
    printf("%d %s\n",uptime_s(),message);
    fflush(stdout);
}

static bool prop(const char *key,const char *wanted)
{
    char value[PROP_VALUE_MAX];
    return __system_property_get(key,value)>0 && !strcmp(value,wanted);
}

static bool read_text(const char *path,char *out,size_t size)
{
    int fd=open(path,O_RDONLY|O_CLOEXEC);
    if (fd<0) return false;
    ssize_t n=read(fd,out,size-1);
    close(fd);
    if (n<=0 || (size_t)n==size-1) return false;
    out[n]=0;
    return true;
}

static bool device(int slot)
{
    char model[64],enforce[16],path[PATH_MAX];
    struct utsname u;
    const char *ver=slot ? "4.14.357-" : "6.18.67-android17-6-";
    return getuid()==0 && !uname(&u) && !strncmp(u.release,ver,strlen(ver)) &&
        prop("ro.product.device","chopin") && prop("ro.build.version.sdk","37") &&
        prop("ro.boot.slot_suffix",slot ? "_b" : "_a") &&
        read_text("/proc/device-tree/model",model,sizeof(model)) && !strcmp(model,"MT6891Z/CZA") &&
        read_text("/sys/fs/selinux/enforce",enforce,sizeof(enforce)) && !strcmp(enforce,"1") &&
        realpath(MISC,path) && !strcmp(path,"/dev/block/sdc1");
}

static bool quiet_ota(void)
{
    struct stat st;
    if (stat("/metadata/ota/state",&st) ? errno!=ENOENT : st.st_size!=0) return false;
    DIR *d=opendir(SNAPSHOTS);
    if (!d) return false;
    struct dirent *e;
    errno=0;
    while ((e=readdir(d))) {
        if (strcmp(e->d_name,".") && strcmp(e->d_name,"..")) break;
    }
    bool ok=!e && errno==0;
    closedir(d);
    return ok;
}

// All commands, paths and arguments below are fixed at build time.
static bool output(const char *const argv[],char *out,size_t capacity)
{
    int fds[2],status;
    if (pipe2(fds,O_CLOEXEC)) return false;
    pid_t pid=fork();
    if (!pid) {
        if (dup2(fds[1],STDOUT_FILENO)<0) _exit(126);
        close(fds[0]);
        close(fds[1]);
        alarm(7);
        execv(argv[0],(char *const *)argv);
        _exit(127);
    }
    close(fds[1]);
    size_t total=0;
    ssize_t n=0;
    while (total<capacity-1 && (n=read(fds[0],out+total,capacity-total-1))>0)
        total+=(size_t)n;
    close(fds[0]);
    out[total]=0;
    return pid>0 && waitpid(pid,&status,0)==pid && WIFEXITED(status) &&
        WEXITSTATUS(status)==0 && total>0 && total<capacity-1 && !n;
}

static bool partitions(void)
{
    for (unsigned i=0;i<12;i++) {
        char hash[384];
        uint64_t size;
        int fd=open(pair[i].path,O_RDONLY|O_CLOEXEC);
        if (fd<0) return false;
        bool ok=!ioctl(fd,BLKGETSIZE64,&size) && size==pair[i].length;
        close(fd);
        const char *args[]={"/system/bin/sha256sum",pair[i].path,NULL};
        if (!ok || !output(args,hash,sizeof(hash)) ||
            strncmp(hash,pair[i].digest,64) || hash[64]!=' ') return false;
    }
    return true;
}

static int boot(const char *op,const char *slot)
{
    const char *args[]={"/system/bin/service","call",HAL,op,slot ? "i32" : NULL,slot,NULL};
    char response[512];
    unsigned exception,value;
    if (!output(args,response,sizeof(response))) return -1;
    int count=sscanf(response,"Result: Parcel( %8x %8x",&exception,&value);
    if (count<1 || exception) return -1;
    if (!strcmp(op,"9")) return 0;
    return count==2 && value<=2 ? (int)value : -1;
}

static bool record(int fd,enum slot_phase phase,uint8_t raw[32])
{
    uint8_t first[32];
    int ro=-1;
    if (ioctl(fd,BLKROGET,&ro)) return false;
    if (phase==HANDOFF_INCOMING ? (ro!=0 && ro!=1) : (ro!=0)) return false;
    return pread(fd,first,32,0)==32 && !memcmp(first,(uint8_t[32]){0},32) &&
        pread(fd,raw,32,2048)==32 && exact_record(raw,phase);
}

static bool confirm(int fd,enum slot_phase phase)
{
    uint8_t a[32],b[32];
    const struct slot_layout *p=layouts+phase;
    return record(fd,phase,a) && quiet_ota() &&
        boot("1",NULL)==p->active && boot("2",NULL)==p->current &&
        boot("3",NULL)==2 && boot("4",NULL)==0 && boot("7","0")==p->ok_a &&
        boot("7","1")==1 && record(fd,phase,b) && !memcmp(a,b,32);
}

static int watchdog(void)
{
    char pid[PROP_VALUE_MAX],path[128],link[128],rc[8192];
    if (!prop("init.svc.watchdogd","running") ||
        __system_property_get("init.svc_debug_pid.watchdogd",pid)<=0 ||
        strlen(pid)>9 || pid[strspn(pid,"0123456789")] || atoi(pid)<=1 ||
        !read_text("/system/etc/init/bootanim.rc",rc,sizeof(rc))) return 0;
    char *profile=strstr(rc,"service watchdogd /system/bin/watchdogd 5 25\n");
    if (!profile || !strstr(profile,"reboot_on_failure reboot,host-watchdog") ||
        strstr(profile,"timeout_period")) return 0;
    snprintf(path,sizeof(path),"/proc/%s/fd",pid);
    DIR *dir=opendir(path);
    if (!dir) return 0;
    struct dirent *e;
    int count=0;
    while ((e=readdir(dir))) {
        ssize_t n=readlinkat(dirfd(dir),e->d_name,link,sizeof(link)-1);
        if (n<0) continue;
        link[n]=0;
        if (!strcmp(link,"/dev/watchdog")) count++;
    }
    closedir(dir);
    return count==1 ? atoi(pid) : 0;
}

static bool monitored(int active,unsigned *count)
{
    char guard[512],scan[8192];
    struct stat st,drm_st;
    bool display_ok=false;
    if (!access("/proc/device-tree/xiaomi,chopin-native-drm",F_OK))
        display_ok=!stat("/dev/dri/card0",&drm_st) && S_ISCHR(drm_st.st_mode);
    else
        display_ok=read_text("/sys/firmware/chopin_scanout",scan,sizeof(scan)) && scan_valid(scan);
    return prop("sys.boot_completed","1") && prop("init.svc.surfaceflinger","running") &&
        !stat("/dev/kvm",&st) && S_ISCHR(st.st_mode) &&
        !access("/proc/device-tree/xiaomi,chopin-vm-session",F_OK) &&
        read_text(SESSION,guard,sizeof(guard)) && ready_sample(guard,uptime_s(),active,count) &&
        display_ok;
}

static bool live(int active)
{
    unsigned a,b;
    int pid=watchdog();
    if (!pid || !monitored(active,&a)) return false;
    sleep(2);
    return pid==watchdog() && monitored(active,&b) && b>a;
}

static bool arm_fallback(int fd)
{
    // LK has already consumed A's sole try. Only the Android BootControl
    // service is allowed to select B from here. No raw metadata write on A.
    int rw=0,ro=1;
    while (uptime_s()<46 && !confirm(fd,HANDOFF_INCOMING)) sleep(1);
    if (uptime_s()>=49 || !confirm(fd,HANDOFF_INCOMING) ||
        prop("sys.boot_completed","1") || uptime_s()>=50) return false;
    if (ioctl(fd,BLKROSET,&rw)) return false;
    if (boot("9","1")==0 &&
        (confirm(fd,HANDOFF_FALLBACK) || confirm(fd,HANDOFF_ACTIVE))) return true;
    if (ioctl(fd,BLKROSET,&ro)) note("misc read-only restore failed");
    return false;
}

static bool confirm_a_ready(int fd)
{
    return confirm(fd,HANDOFF_ACTIVE) || confirm(fd,HANDOFF_PERSISTENT_A) ||
        confirm(fd,HANDOFF_A_SUCCESS_TRIES);
}

static int run_a(int fd)
{
    uint8_t initial[32];
    bool native_drm=!access("/proc/device-tree/xiaomi,chopin-native-drm",F_OK);
    bool persistent_a=record(fd,HANDOFF_PERSISTENT_A,initial) ||
        record(fd,HANDOFF_A_SUCCESS_TRIES,initial);
    if (!persistent_a && !record(fd,HANDOFF_INCOMING,initial)) {
        note("no recognized A handoff state");
        return 1;
    }
    if (!native_drm && !persistent_a) {
        if (!arm_fallback(fd)) {
            note("fallback not verified, keeping boot deadline");
            return 2;
        }
        note("B selected by BootControl");
    }
    while (uptime_s()<132) {
        if (prop("sys.boot_completed","1") && confirm_a_ready(fd) && (live(1) || live(0))) {
            unsigned count;
            bool already_active=monitored(1,&count);
            if (!device(0) || !partitions() || !confirm_a_ready(fd) ||
                (!already_active && !monitored(0,&count)) || !watchdog() || uptime_s()>=140) break;
            if (!already_active) {
                int session=open(SESSION,O_WRONLY|O_CLOEXEC);
                if (session<0) break;
                ssize_t n=write(session,"activate\n",9);
                close(session);
                if (n!=9 || !monitored(1,&count)) break;
            }
            note(native_drm ? "Android active, native DRM & watchdog verified, B fallback intact"
                            : "Android active, watchdog present, next B");
            return 0;
        }
        sleep(1);
    }
    note("admission failed, keeping boot deadline");
    return 3;
}

static bool control_idle(void)
{
    char temp[24],capacity[24];
    if (!prop("sys.boot_completed","1") ||
        !read_text("/sys/class/power_supply/battery/temp",temp,sizeof(temp)) ||
        !read_text("/sys/class/power_supply/battery/capacity",capacity,sizeof(capacity)) ||
        atoi(capacity)<0 || atoi(capacity)>100)
        return false;
    DIR *d=opendir("/proc");
    if (!d) return false;
    struct dirent *e;
    bool busy=false;
    while ((e=readdir(d))) {
        if (strspn(e->d_name,"0123456789")!=strlen(e->d_name) || strlen(e->d_name)>9)
            continue;
        char path[64],comm[64];
        snprintf(path,sizeof(path),"/proc/%.9s/comm",e->d_name);
        if (!read_text(path,comm,sizeof(comm))) continue;
        if (!strncmp(comm,"crosvm",6) || !strncmp(comm,"qemu-system-",12)) {
            busy=true;
            break;
        }
    }
    closedir(d);
    if (busy) return false;
    // The control ROM always runs an idle manager. Only a running workload
    // should veto an owner-initiated switch. Fail closed on client changes.
    const char *cli="/data/local/Droidspaces/bin/droidspaces";
    const char *hash_args[]={"/system/bin/sha256sum",cli,NULL};
    const char *args[]={cli,"show","--json",NULL};
    char data[512];
    struct stat st;
    if (lstat(cli,&st) || !S_ISREG(st.st_mode) || st.st_uid!=0 || st.st_mode&0022 ||
        !output(hash_args,data,sizeof(data)) ||
        strncmp(data,"9c968e8c70e1e7dbc5f126b57adc248cba622e3fb8c371fc8ac9489948998a87 ",65))
        return false;
    return output(args,data,sizeof(data)) && no_containers(data);
}

static bool replace(int fd,enum slot_phase from,enum slot_phase to,const uint8_t next[32])
{
    uint8_t buf[32];
    if (!exact_record(next,to) || !record(fd,from,buf) || !quiet_ota()) return false;
    return pwrite(fd,next,32,2048)==32 && !fsync(fd) && record(fd,to,buf) &&
           !memcmp(buf,next,32);
}

// This action is offered only to the owner in the manager on the rescue ROM.
// Never select A from a boot event or retry an unsuccessful attempt.
static int enter_from_b(int fd)
{
    uint8_t before[32],next[32],now[32];
    if (!control_idle() || !confirm(fd,HANDOFF_CONTROL) || !record(fd,HANDOFF_CONTROL,before)) {
        note("B busy, OTA pending, temperature, battery or slot mismatch");
        return 4;
    }
    sync();
    if (!confirm(fd,HANDOFF_CONTROL) || !device(1)) return 4;
    if (boot("9","0") || !confirm(fd,HANDOFF_SELECTED) ||
        !record(fd,HANDOFF_SELECTED,next) || !single_attempt(next) ||
        !replace(fd,HANDOFF_SELECTED,HANDOFF_SINGLE,next) || !confirm(fd,HANDOFF_SINGLE))
        goto restore;
    note("one A attempt selected, B retained");
    sync();
    if (__system_property_set("sys.powerctl","reboot")==0) {
        sleep(12);
        // Do not leave the single boot armed if Android declined to reboot.
    }
restore:
    if (record(fd,HANDOFF_SINGLE,now)) replace(fd,HANDOFF_SINGLE,HANDOFF_CONTROL,before);
    else if (record(fd,HANDOFF_SELECTED,now)) replace(fd,HANDOFF_SELECTED,HANDOFF_CONTROL,before);
    note(confirm(fd,HANDOFF_CONTROL) ? "selection cancelled, B restored" :
         "could not verify B, check boot metadata before reboot");
    return 5;
}

int main(int argc,char **argv)
{
    if (argc!=2) return 64;
    bool startup=!strcmp(argv[1],"handoff");
    bool action=!strcmp(argv[1],"action");
    bool ready=!strcmp(argv[1],"ready");
    if (!startup && !action && !ready && strcmp(argv[1],"inspect")) return 64;
    int slot=prop("ro.boot.slot_suffix","_b");
    if (startup && slot) return 0;
    if (!device(slot) || !quiet_ota()) {
        note("device or OTA mismatch");
        return 6;
    }
    if (!partitions()) {
        note("different boot pair, no changes");
        return 7;
    }
    note("12 partitions match");
    int fd=open(MISC,(action && slot ? O_RDWR : O_RDONLY)|O_CLOEXEC);
    if (fd<0) {
        note("cannot read misc");
        return 8;
    }
    int result;
    if (startup) result=run_a(fd);
    else if (action && slot) result=enter_from_b(fd);
    else {
        bool ok=slot ? confirm(fd,HANDOFF_CONTROL) : confirm_a_ready(fd);
        if (ok && !slot) ok=live(1);
        if (ready) ok=ok && slot && control_idle();
        note(!ok ? "inspection failed" : slot ? "B active, both slots confirmed" :
             "A active, watchdog and display verified, B fallback intact");
        result=ok ? 0 : 9;
    }
    close(fd);
    return result;
}
