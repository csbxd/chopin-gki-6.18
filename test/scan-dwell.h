// SPDX-License-Identifier: GPL-2.0-only
// Only standalone init. Keep pixels private and repeat identical frames.
static int check_environment(void) {
  int sensors = 0, peak = 0;
  long cell = pm_number("/sys/class/power_supply/battery/temp");
  if (trial_wdt < 0 || cell <= 0 || cell >= 500) return -1;
  if (cell >= 450) {
    if (pm_number("/sys/class/power_supply/usb/online") != 0 ||
        pm_number("/sys/class/power_supply/usb/present") != 0) return -1;
    FILE *s = fopen("/sys/class/power_supply/battery/status", "r");
    char status[32];
    if (!s) return -1;
    int ok = fgets(status, sizeof(status), s) && !strcmp(status, "Discharging\n");
    fclose(s);
    if (!ok) return -1;
  }
  for (int i=0; i<64; i++) {
    char path[128], type[64];
    snprintf(path,sizeof(path),"/sys/class/thermal/thermal_zone%d/type",i);
    FILE *f=fopen(path,"r");
    if (!f) continue;
    int ok=fscanf(f,"%63s",type);
    fclose(f);
    if (ok!=1 || strncmp(type,"lvts-",5)) continue;
    snprintf(path,sizeof(path),"/sys/class/thermal/thermal_zone%d/temp",i);
    long t=pm_number(path);
    if (t<=0 || t>=84000) return -1;
    if (t>peak) peak=t;
    sensors++;
  }
  if (sensors!=17 || pm_ms(CLOCK_BOOTTIME)>95000) return -1;
  printf("chopin dwell temp=%d cell=%ld\n",peak,cell);
  return ioctl(trial_wdt,WDIOC_KEEPALIVE,0);
}

static int observe_display(const char *phase) {
  if (check_environment()) return -1;
  char line[300];
  FILE *f=fopen("/sys/firmware/chopin_scanout","r");
  if (!f) return -1;
  char *s=fgets(line,sizeof(line),f);
  fclose(f);
  if (!s) return -1;
  printf("chopin dwell %s ms=%ld %s",phase,pm_ms(CLOCK_BOOTTIME),line);
  return 0;
}

static int scan_dwell(void) {
  if (access("/proc/device-tree/xiaomi,chopin-scanout-check",F_OK))
    return 0;
  for (int i=0;i<40;i++) {
    if (!(i%5)) {
      if (observe_display("idle")) return -1;
    } else if (check_environment()) return -1;
    sleep(1);
  }
  if (observe_display("before")) return -1;
  int fd=open("/dev/fb0",O_RDWR|O_CLOEXEC);
  struct fb_fix_screeninfo fix;
  struct fb_var_screeninfo var;
  if (fd<0 || ioctl(fd,FBIOGET_FSCREENINFO,&fix) ||
      ioctl(fd,FBIOGET_VSCREENINFO,&var) || var.bits_per_pixel!=32 ||
      var.xres!=1080 || var.yres!=2400 || var.xoffset || var.yoffset ||
      fix.line_length!=4320 || fix.smem_len<4320*2400) return -1;
  size_t size=4320*2400;
  unsigned char *pixels=malloc(size);
  if (!pixels || pread(fd,pixels,size,0)!=(ssize_t)size) return -1;
  for (int i=0;i<120;i++) {
    if (pwrite(fd,pixels,size,0)!=(ssize_t)size) return -1;
    if (i==0 || i%20==19) {
      if (observe_display("copy")) return -1;
    }
    usleep(40000);
  }
  free(pixels);
  if (observe_display("written")) return -1;
  if (ioctl(fd,FBIOBLANK,FB_BLANK_POWERDOWN)) return -1;
  usleep(700000);
  int ret=observe_display("blank");
  if (ioctl(fd,FBIOBLANK,FB_BLANK_UNBLANK) || ret) return -1;
  sleep(1);
  if (observe_display("unblank")) return -1;
  close(fd);
  puts("chopin dwell finished frames=120");
  return 0;
}

#ifdef SCAN_COPY_LOAD
// Diagnostic only. Load private anonymous memory, never the video aperture.
struct copy_stat {
  unsigned long blocks;
  int ready;
  int abort;
};
static void copy_worker(struct copy_stat *s, int cpu, long until) {
  const size_t bytes = 16 * 1024 * 1024;
  cpu_set_t mask;
  CPU_ZERO(&mask);
  CPU_SET(cpu, &mask);
  if (sched_setaffinity(0, sizeof(mask), &mask)) _exit(2);
  unsigned char *a = malloc(bytes), *b = malloc(bytes);
  if (!a || !b) _exit(3);
  memset(a, cpu + 1, bytes);
  memset(b, 0, bytes);
  __atomic_store_n(&s->ready, 1, __ATOMIC_RELEASE);
  unsigned long n = 0;
  while (pm_ms(CLOCK_MONOTONIC) < until && !__atomic_load_n(&s->abort, __ATOMIC_RELAXED)) {
    a[n % bytes]++;
    memcpy(b, a, bytes);
    asm volatile("" : : "r"(b) : "memory");
    unsigned char *tmp = a;
    a = b;
    b = tmp;
    n++;
  }
  s->blocks = n;
  _exit(!n || memcmp(a,b,bytes) != 0);
}

static int copy_load(int workers) {
  pid_t child[8];
  int rc=0, n=0;
  struct copy_stat *s=mmap(NULL, sizeof(*s)*8, PROT_READ|PROT_WRITE,
                           MAP_SHARED|MAP_ANONYMOUS,-1,0);
  if (s==MAP_FAILED || check_environment()) return -1;
  long start=pm_ms(CLOCK_MONOTONIC);
  printf("chopin load workers=%d\n",workers);
  for (;n<workers;n++) {
    child[n]=fork();
    if (!child[n]) copy_worker(s+n,7-n,start+1600);
    if (child[n]<0) {rc=-1;break;}
  }
  for (int j=0; !rc && j<4; j++) {
    usleep(235000);
    if (observe_display("load")) rc=-1;
  }
  int ready=0;
  unsigned long blocks=0;
  for (int i=0; i<n; i++) {
    ready += __atomic_load_n(&s[i].ready, __ATOMIC_ACQUIRE);
    if (rc) __atomic_store_n(&s[i].abort, 1, __ATOMIC_RELAXED);
  }
  for (int i=0; i<n; i++) {
    int status=0;
    if (waitpid(child[i],&status,0)!=child[i] || status!=0) rc=-1;
    blocks+=s[i].blocks;
  }
  printf("chopin load ready=%d completed=%d mib=%lu duration_ms=%ld\n",
         ready,!rc,blocks*16,pm_ms(CLOCK_MONOTONIC)-start);
  munmap(s,sizeof(*s)*8);
  return rc || ready!=workers || observe_display("after_load") ? -1 : 0;
}
#endif
