"""Verify MT6893 /dev/camera-mfb (MSS + MSF) ABI, DMA bounds, execution, and teardown."""
from pathlib import Path
import subprocess, tempfile

here = Path(__file__).resolve()
src = (here.parents[1] / "chopin/chopin-cam-mfb.h").read_text()

code = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;

#define __user
#define __iomem
#define THIS_MODULE NULL
#define MISC_DYNAMIC_MINOR 255
#define GFP_KERNEL 0
#define BIT(n) (1U << (n))
#define BIT_ULL(n) (1ULL << (n))
#define IMAGE1_GATES (BIT(0) | BIT(2) | BIT(6) | BIT(8))
#define BUILD_BUG_ON(x) _Static_assert(!(x), #x)
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#define READ_ONCE(x) (*(volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) (*(volatile __typeof__(x) *)&(x) = (v))
#define clamp_t(type, val, lo, hi) ((type)(val) < (type)(lo) ? (type)(lo) : ((type)(val) > (type)(hi) ? (type)(hi) : (type)(val)))
#define msecs_to_jiffies(m) (m)
#define u64_to_user_ptr(x) ((void *)(uintptr_t)(x))
#define ERESTARTSYS 512
#define guard(x) (void)
#define mutex(m) (m)

struct mutex { int v; };
typedef struct { int v; } spinlock_t;
typedef struct { int v; } wait_queue_head_t;
struct device { int id; };
struct inode { int id; };
struct file;
struct file_operations {
	void *owner;
	int (*open)(struct inode *, struct file *);
	int (*release)(struct inode *, struct file *);
	long (*unlocked_ioctl)(struct file *, unsigned int, unsigned long);
};
struct miscdevice {
	int minor;
	const char *name;
	const struct file_operations *fops;
	struct device *parent;
	unsigned short mode;
};
struct file { void *private_data; };

static void mutex_init(struct mutex *m) { m->v = 0; }
static void mutex_lock(struct mutex *m) { m->v++; }
static void mutex_unlock(struct mutex *m) { m->v--; }
static void spin_lock_init(spinlock_t *l) { l->v = 0; }
#define spin_lock_irqsave(l, f) do { (void)(l); (f) = 0; } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(l); (void)(f); } while (0)
static void init_waitqueue_head(wait_queue_head_t *w) { w->v = 0; }
static int wake_calls;
static void wake_up_interruptible_all(wait_queue_head_t *w) { (void)w; wake_calls++; }
#define wait_event_interruptible_timeout(wq, cond, timeout) ((cond) ? (long)(timeout) : 0L)

static void *devm_kzalloc(struct device *d, size_t n, int f) { (void)d; (void)f; return calloc(1, n); }
static void *kzalloc(size_t n, int f) { (void)f; return calloc(1, n); }
static void kfree(const void *p) { free((void *)p); }
static void *kvcalloc(size_t n, size_t sz, int f) { (void)f; return calloc(n, sz); }
static void kvfree(const void *p) { free((void *)p); }
static int copy_from_user(void *dst, const void *src, size_t n) { memcpy(dst, src, n); return 0; }
static int copy_to_user(void *dst, const void *src, size_t n) { memcpy(dst, src, n); return 0; }
static int misc_register(struct miscdevice *m) { (void)m; return 0; }
static int devm_add_action_or_reset(struct device *d, void (*fn)(void *), void *arg) { (void)d; (void)fn; (void)arg; return 0; }
static void receiver_drop(void *d) { (void)d; }
static int sysfs_emit_at(char *buf, int n, const char *fmt, ...) { (void)buf; (void)n; (void)fmt; return 0; }

static u32 mss_regs[1024], msf_regs[1024], img1_cg[4], larb9[256];
static int mss_starts, msf_starts, stall_mss, stall_msf;

static u32 readl(const void *addr)
{
	return *(const u32 *)addr;
}

static void writel(u32 val, void *addr)
{
	*(u32 *)addr = val;
	if (addr == &mss_regs[0x50c / 4] && val == 1) {
		mss_starts++;
		if (!stall_mss)
			mss_regs[0x508 / 4] |= 1;
	} else if (addr == &mss_regs[0x508 / 4] && (val & 1)) {
		mss_regs[0x508 / 4] &= ~1U;
	} else if (addr == &msf_regs[0x7cc / 4] && val == 1) {
		msf_starts++;
		if (!stall_msf)
			msf_regs[0x7c8 / 4] |= 1;
	} else if (addr == &msf_regs[0x7c8 / 4] && (val & 1)) {
		msf_regs[0x7c8 / 4] &= ~1U;
	}
}

#define readl_poll_timeout(addr, val, cond, delay_us, timeout_us) ({ \
	(val) = readl(addr); \
	(cond) ? 0 : -ETIMEDOUT; \
})

struct cam { struct device *dev; bool fault; struct mutex lock; };
struct cam_heap { struct mutex map_lock; };
struct isp_island { void *cg; };
struct image_bus { struct isp_island unit[3]; void *larb[3]; };
struct preview_link { void *unit[42]; };
struct mfb_client;
struct receiver {
	struct cam *cam;
	struct cam_heap *heap;
	struct image_bus *images;
	struct preview_link *link;
	struct mfb_client *mfb;
};

static bool allow_uid = true, dip_up = true, isp_up = true;
static bool camera_uid(void) { return allow_uid; }
static bool dip_powered(struct receiver *r) { (void)r; return dip_up; }
static bool isp_ready(struct receiver *r) { (void)r; return isp_up; }

/* Valid non-firmware DMA-BUF span: [0x20000000 .. 0x20100000) */
static u32 preview_span(struct cam_heap *h, u32 base, u32 offset, u32 length)
{
	u64 s = (u64)base + offset;
	u64 e = s + length;
	(void)h;
	if (!length || s < 0x20000000ULL || e > 0x20100000ULL)
		return 0;
	return 1;
}
''' + src + r'''
int main(void)
{
	struct device dev = { .id = 1 };
	struct cam cam = { .dev = &dev };
	struct cam_heap heap = {};
	struct image_bus img = {};
	struct preview_link link = {};
	struct receiver r = { .cam = &cam, .heap = &heap, .images = &img, .link = &link };
	struct inode ino = {};
	struct file f1 = {}, f2 = {};

	img.unit[0].cg = img1_cg;
	img.larb[0] = larb9;
	for (int p = 18; p <= 25; p++)
		larb9[0x380 / 4 + p] = 0xaa01;
	link.unit[32] = msf_regs;
	link.unit[33] = mss_regs;

	assert(!mfb_setup(&r));
	assert(r.mfb != NULL);

	/* ABI ioctl numbers vs stock 64-bit camera_mfb.h */
	assert(_IOC_NR(MFB_IOC_MSS_RESET) == 0);
	assert(_IOC_NR(MFB_IOC_MSF_RESET) == 1);
	assert(_IOC_NR(MFB_IOC_MSS_READ_REG) == 6 && _IOC_SIZE(MFB_IOC_MSS_READ_REG) == 16);
	assert(_IOC_NR(MFB_IOC_MSF_READ_REG) == 7 && _IOC_SIZE(MFB_IOC_MSF_READ_REG) == 16);
	assert(_IOC_NR(MFB_IOC_MSS_WRITE_REG) == 8 && _IOC_SIZE(MFB_IOC_MSS_WRITE_REG) == 16);
	assert(_IOC_NR(MFB_IOC_MSF_WRITE_REG) == 9 && _IOC_SIZE(MFB_IOC_MSF_WRITE_REG) == 16);
	assert(_IOC_NR(MFB_IOC_MSS_WAIT_IRQ) == 10 && _IOC_SIZE(MFB_IOC_MSS_WAIT_IRQ) == 28);
	assert(_IOC_NR(MFB_IOC_MSF_WAIT_IRQ) == 11 && _IOC_SIZE(MFB_IOC_MSF_WAIT_IRQ) == 28);
	assert(_IOC_NR(MFB_IOC_MSS_CLEAR_IRQ) == 12 && _IOC_SIZE(MFB_IOC_MSS_CLEAR_IRQ) == 12);
	assert(_IOC_NR(MFB_IOC_MSF_CLEAR_IRQ) == 13 && _IOC_SIZE(MFB_IOC_MSF_CLEAR_IRQ) == 12);
	assert(_IOC_NR(MFB_IOC_MSS_ENQUE_REQ) == 14 && _IOC_SIZE(MFB_IOC_MSS_ENQUE_REQ) == 24);
	assert(_IOC_NR(MFB_IOC_MSF_ENQUE_REQ) == 15 && _IOC_SIZE(MFB_IOC_MSF_ENQUE_REQ) == 24);
	assert(_IOC_NR(MFB_IOC_MSS_DEQUE_REQ) == 16 && _IOC_SIZE(MFB_IOC_MSS_DEQUE_REQ) == 24);
	assert(_IOC_NR(MFB_IOC_MSF_DEQUE_REQ) == 17 && _IOC_SIZE(MFB_IOC_MSF_DEQUE_REQ) == 24);

	/* Disabled or unpowered must fail */
	f1.private_data = &r.mfb->misc;
	assert(mfb_open(&ino, &f1) == -EHOSTDOWN);
	r.mfb->enabled = true;
	allow_uid = false;
	assert(mfb_open(&ino, &f1) == -EACCES);
	allow_uid = true;
	img1_cg[0] = BIT(8); /* MSS clock gated */
	assert(mfb_open(&ino, &f1) == -EHOSTDOWN);
	img1_cg[0] = 0;
	larb9[0x380 / 4 + 25] = 0xaa00; /* LARB9 MFB port disabled */
	assert(mfb_open(&ino, &f1) == -EHOSTDOWN);
	larb9[0x380 / 4 + 25] = 0xaa01;

	assert(!mfb_open(&ino, &f1));
	f2.private_data = &r.mfb->misc;
	assert(!mfb_open(&ino, &f2));
	assert(r.mfb->users == 2 && r.mfb->opens == 2);

	/* Reject raw register writes */
	struct mfb_reg_struct rs = { .module = 0, .addr = 0x500, .val = 0xdeadbeef };
	struct mfb_reg_io rio = { .data = (uintptr_t)&rs, .count = 1 };
	assert(mfb_ioctl(&f1, MFB_IOC_MSS_WRITE_REG, (unsigned long)&rio) == -EPERM);
	assert(mfb_ioctl(&f1, MFB_IOC_MSF_WRITE_REG, (unsigned long)&rio) == -EPERM);
	assert(r.mfb->writes_blocked == 2);

	/* Reject invalid MSS DMA addresses */
	struct mfb_mss_config mcfg = {};
	struct mfb_mss_request mreq = { .req_num = 1, .configs = (uintptr_t)&mcfg, .exec = 0 };
	mcfg.tpipe_used = 1;
	mcfg.cmdq_base[0] = 0x10000000; /* outside valid span */
	assert(mfb_ioctl(&f1, MFB_IOC_MSS_ENQUE_REQ, (unsigned long)&mreq) == -ERANGE);
	assert(r.mfb->bad_addr == 2 && mss_starts == 0);

	mcfg.cmdq_base[0] = 0x20001000;
	mcfg.tdri_base[0] = 0x30000000; /* bad tdri */
	assert(mfb_ioctl(&f1, MFB_IOC_MSS_ENQUE_REQ, (unsigned long)&mreq) == -ERANGE);
	assert(r.mfb->bad_addr == 3 && mss_starts == 0);

	mcfg.tdri_base[0] = 0x20002000;
	mcfg.update_dma_en[0] = 1;
	mcfg.dmas[0].iy_base = 0x20003000;
	mcfg.dmas[0].oy_base = 0x12345000; /* bad oy */
	assert(mfb_ioctl(&f1, MFB_IOC_MSS_ENQUE_REQ, (unsigned long)&mreq) == -ERANGE);
	assert(r.mfb->bad_addr == 4 && mss_starts == 0);

	/* Valid 2-tile MSS execution */
	mcfg.tpipe_used = 2;
	mcfg.cqlp_eng_en = 1;
	mcfg.cmdq_enable[0] = 0x11; mcfg.cmdq_base[0] = 0x20001000; mcfg.cqlp_cmd_num[0] = 5;
	mcfg.tdri_base[0] = 0x20002000; mcfg.update_dma_en[0] = 1;
	mcfg.dmas[0] = (struct mfb_mss_dma){ 0x20003000, 0x20004000, 0x20005000, 0x20006000 };
	mcfg.cmdq_enable[1] = 0x22; mcfg.cmdq_base[1] = 0x20007000; mcfg.cqlp_cmd_num[1] = 7;
	mcfg.tdri_base[1] = 0x20008000; mcfg.update_dma_en[1] = 0;

	assert(!mfb_ioctl(&f1, MFB_IOC_MSS_ENQUE_REQ, (unsigned long)&mreq));
	assert(mss_starts == 2 && r.mfb->mss_tiles == 2 && r.mfb->mss_enques == 1);
	assert(mss_regs[0x604 / 4] == 1);
	assert(mss_regs[0x504 / 4] == 0x22 && mss_regs[0x500 / 4] == 0x20007000);
	assert(mss_regs[0x600 / 4] == 7 && mss_regs[0x804 / 4] == 0x20008000);
	assert(mss_regs[0xa00 / 4] == 0x20003000 && mss_regs[0x940 / 4] == 0x20006000);
	assert((mss_regs[0x508 / 4] & 1) == 0); /* cleared W1C */

	/* f2 should NOT see f1's completion */
	struct mfb_wait_irq wirq = { .clear = MFB_IRQ_WAIT_CLEAR, .type = MFB_IRQ_TYPE_MSS, .status = 1, .timeout = 10 };
	assert(mfb_ioctl(&f2, MFB_IOC_MSS_WAIT_IRQ, (unsigned long)&wirq) == -EFAULT);

	/* f1 waits and deques cleanly */
	wirq = (struct mfb_wait_irq){ .clear = MFB_IRQ_WAIT_CLEAR, .type = MFB_IRQ_TYPE_MSS, .status = 1, .timeout = 100 };
	assert(!mfb_ioctl(&f1, MFB_IOC_MSS_WAIT_IRQ, (unsigned long)&wirq));
	assert(wirq.status == 1 && wirq.user_key == 1);

	struct mfb_mss_config mout = {};
	struct mfb_mss_request mdreq = { .req_num = 0, .configs = (uintptr_t)&mout };
	assert(!mfb_ioctl(&f1, MFB_IOC_MSS_DEQUE_REQ, (unsigned long)&mdreq));
	assert(mdreq.req_num == 1 && mout.cmdq_base[1] == 0x20007000);

	/* Safe register read */
	rs = (struct mfb_reg_struct){ .addr = 0x500 };
	assert(!mfb_ioctl(&f1, MFB_IOC_MSS_READ_REG, (unsigned long)&rio));
	assert(rs.val == 0x20007000 && r.mfb->reads == 1);

	/* Valid MSF execution on f2 */
	struct mfb_msf_config fcfg = {};
	fcfg.tpipe_used = 1;
	fcfg.cqlp_eng_en = 1;
	fcfg.cmdq_enable[0] = 0x33;
	fcfg.cmdq_base[0] = 0x20010000;
	fcfg.cqlp_cmd_num[0] = 9;
	fcfg.tdri_base[0] = 0x20011000;
	struct mfb_msf_request freq = { .req_num = 1, .configs = (uintptr_t)&fcfg };
	assert(!mfb_ioctl(&f2, MFB_IOC_MSF_ENQUE_REQ, (unsigned long)&freq));
	assert(msf_starts == 1 && r.mfb->msf_tiles == 1 && r.mfb->msf_enques == 1);
	assert(msf_regs[0x7c0 / 4] == 0x20010000 && msf_regs[0x804 / 4] == 0x20011000);
	assert((msf_regs[0x7c8 / 4] & 1) == 0);

	wirq = (struct mfb_wait_irq){ .clear = MFB_IRQ_WAIT_CLEAR, .type = MFB_IRQ_TYPE_MSF, .status = 1, .timeout = 100 };
	assert(!mfb_ioctl(&f2, MFB_IOC_MSF_WAIT_IRQ, (unsigned long)&wirq));
	struct mfb_msf_config fout = {};
	struct mfb_msf_request fdreq = { .configs = (uintptr_t)&fout };
	assert(!mfb_ioctl(&f2, MFB_IOC_MSF_DEQUE_REQ, (unsigned long)&fdreq));
	assert(fdreq.req_num == 1 && fout.cmdq_base[0] == 0x20010000);

	/* Hardware stall returns -ETIMEDOUT */
	stall_mss = 1;
	assert(mfb_ioctl(&f1, MFB_IOC_MSS_ENQUE_REQ, (unsigned long)&mreq) == -ETIMEDOUT);
	stall_mss = 0;

	/* Quiesce & release */
	assert(!mfb_quiesce(r.mfb));
	assert(!r.mfb->enabled);
	assert(!mfb_release(&ino, &f1));
	assert(!mfb_release(&ino, &f2));
	assert(r.mfb->users == 0 && !cam.fault);
	char sbuf[16];
	assert(mfb_stats(&r, sbuf, 0) == 0);

	puts("camera-mfb ok");
	return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / "t.c"
    b = Path(tmp) / "t"
    c.write_text(code)
    subprocess.run(["gcc", "-Wall", "-Werror", "-fsanitize=undefined", str(c), "-o", str(b)], check=True)
    subprocess.run([str(b)], check=True)
