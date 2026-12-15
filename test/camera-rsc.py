"""Check /dev/camera-rsc ABI, DMA bounds, IRQ ring, wait/deque and quiesce safety."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / 'chopin/chopin-cam-rsc.h').read_text()
cmdq = (root / 'chopin/chopin-cam-cmdq.h').read_text()
span_fn = cmdq[cmdq.index('static u32 preview_span('):cmdq.index('static void preview_measure(')]

code = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

typedef uint32_t u32;
typedef int32_t s32;
typedef uint64_t u64;
typedef int irqreturn_t;
#define IRQ_HANDLED 1
#define ERESTARTSYS 512
#define BIT(n) (1U << (n))
#define BIT_ULL(n) (1ULL << (n))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define BUILD_BUG_ON(x) _Static_assert(!(x), "invalid")
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define lower_32_bits(v) ((u32)(v))
#define max_t(t, a, b) ((t)(a) > (t)(b) ? (t)(a) : (t)(b))
#define clamp_t(t, v, lo, hi) ((t)(v) < (t)(lo) ? (t)(lo) : (t)(v) > (t)(hi) ? (t)(hi) : (t)(v))
#define container_of(p, t, m) ((t *)((char *)(p) - __builtin_offsetof(t, m)))
#define guard(x) (void)
#define __iomem
#define __user
#define u64_to_user_ptr(p) ((void *)(uintptr_t)(p))
#define IPE_GATES (BIT(1) | BIT(2) | BIT(5))

typedef int spinlock_t;
typedef int wait_queue_head_t;
typedef int atomic_t;
struct miscdevice { int id; };
struct inode { int dummy; };
struct file { void *private_data; };
struct dma_buf { u32 size; };
struct cam_iova_item { struct dma_buf *buf; struct { u64 start; } map; u32 region; };
struct cam_heap { int map_lock; u32 map_count; struct cam_iova_item map_list[8]; atomic_t clients; };
struct isp_island { void *pwr, *cg, *core; };
struct image_bus { struct isp_island unit[3]; void *larb[3]; };
struct dip_client { bool verified; };
struct cam { int lock; bool fault; };
struct rsc_client;
struct receiver {
	struct cam *cam;
	struct cam_heap *heap;
	struct image_bus *images;
	struct dip_client *dip;
	struct rsc_client *rsc;
	void *raw;
	bool armed;
	void *held;
	u32 owned_img;
};

static bool uid_ok = true, dip_ok = true, isp_ok = true, reset_hang, irq_on;
static u32 rsc_regs[1024], ipe_pwr = 0xd, ipe_cg = 0, larb20[1024];
static int wake_wait_cnt, wake_idle_cnt, irq_enables, irq_disables;
static int wait_force_ret;

static bool camera_uid(void) { return uid_ok; }
static bool dip_powered(struct receiver *r) { (void)r; return dip_ok; }
static bool isp_ready(struct receiver *r) { (void)r; return isp_ok; }
static int atomic_read(atomic_t *v) { return *v; }
#define spin_lock_irqsave(l, f) do { (f) = 0; (void)(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(l); (void)(f); } while (0)
static void wake_up_interruptible_all(wait_queue_head_t *q) { (void)q; wake_wait_cnt++; }
static void wake_up_all(wait_queue_head_t *q) { (void)q; wake_idle_cnt++; }
static void enable_irq(int irq) { (void)irq; irq_on = true; irq_enables++; }
static void disable_irq(int irq) { (void)irq; irq_on = false; irq_disables++; }
static void usleep_range(unsigned a, unsigned b) { (void)a; (void)b; }
static unsigned long msecs_to_jiffies(unsigned ms) { return ms; }
static int raw_session_start(void *raw, bool b) { (void)raw; (void)b; return 0; }
static int raw_session_stop(void *raw) { (void)raw; return 0; }
static int image_start(struct image_bus *b, bool f) { (void)b; (void)f; return 0; }
static int image_stop(struct image_bus *b) { (void)b; return 0; }
static int copy_from_user(void *d, const void *s, size_t n) { if (!s) return 1; memcpy(d, s, n); return 0; }
static int copy_to_user(void *d, const void *s, size_t n) { if (!d) return 1; memcpy(d, s, n); return 0; }

#define wait_event_timeout(wq, cond, t) ((cond) ? (long)(t) : 0L)
#define wait_event_interruptible_timeout(wq, cond, t) \
	(wait_force_ret < 0 ? (long)wait_force_ret : ((cond) ? (long)(t) : 0L))

static u32 readl(void *p) {
	u32 v = *(u32 *)p;
	if (p == rsc_regs + 0x14 / 4)
		rsc_regs[0x14 / 4] = 0; /* read-clear */
	return v;
}
static void writel(u32 v, void *p) {
	if (p == rsc_regs + 0x00 / 4) {
		/* Match hardware: bit 1 (SW_RST_ST) latches high when reset completes. */
		if (!reset_hang)
			v |= 2;
	}
	*(u32 *)p = v;
}
#define readl_poll_timeout(p, v, cond, gap, limit) ({ (v) = readl(p); (cond) ? 0 : -ETIMEDOUT; })

''' + span_fn + src[src.index('#define RSC_MAX_FRAMES'):src.index('static const struct file_operations rsc_ops')] + r'''

static struct rsc_config valid_cfg(void) {
	struct rsc_config cfg = {
		.ctrl = 0x101,
		.size = (288U) | ((162U - 1U) << 16),
		.imgi_c_base = 0x10000000,
		.imgi_c_stride = 288,
		.imgi_p_base = 0x10100000,
		.imgi_p_stride = 288,
		.mvi_base = 0x10200000,
		.mvi_stride = 384,
		.apli_c_base = 0x10000000 + 288 * 161,
		.apli_p_base = 0x10100000 + 288 * 161,
		.mvo_base = 0x10300000,
		.mvo_stride = 384,
		.bvo_base = 0x10400000,
		.bvo_stride = 160,
	};
	return cfg;
}

int main(void) {
	BUILD_BUG_ON(sizeof(struct rsc_config) != 168);
	BUILD_BUG_ON(sizeof(struct rsc_request) != 16);
	BUILD_BUG_ON(sizeof(struct rsc_wait_irq) != 28);
	BUILD_BUG_ON(sizeof(struct rsc_clear_irq) != 12);
	/* Exact userspace ioctl numbers from libmtkcam_rsc.so */
	assert(RSC_IOC_RESET == 0x7200U);
	assert(RSC_IOC_WAIT_IRQ == 0x401c7205U);
	assert(RSC_IOC_CLEAR_IRQ == 0x400c7206U);
	assert(RSC_IOC_ENQUE_REQ == 0xc0107209U);
	assert(RSC_IOC_DEQUE_REQ == 0xc010720cU);

	struct cam cam = {};
	struct dma_buf bufs[6] = {
		{ 65536 }, { 65536 }, { 65536 }, { 65536 }, { 65536 }, { 65536 },
	};
	struct cam_heap heap = { .map_count = 6 };
	for (int i = 0; i < 5; i++) {
		heap.map_list[i].buf = &bufs[i];
		heap.map_list[i].map.start = 0x210000000ULL + ((u64)i << 20);
	}
	/* Entry 5 is a CCU firmware region: must be rejected by preview_span. */
	heap.map_list[5].buf = &bufs[5];
	heap.map_list[5].map.start = 0x240000000ULL;
	heap.map_list[5].region = 1;

	larb20[0x390 / 4] = 0xaa01;
	larb20[0x394 / 4] = 0xaa01;
	struct image_bus images = {};
	images.unit[2] = (struct isp_island){ .pwr = &ipe_pwr, .cg = &ipe_cg, .core = rsc_regs };
	images.larb[2] = larb20;
	struct dip_client dip = { .verified = true };
	struct rsc_client c = { .regs = rsc_regs, .irq = 390 };
	struct receiver r = { .cam = &cam, .heap = &heap, .images = &images, .dip = &dip, .rsc = &c };
	c.r = &r;

	/* Trial check */
	assert(!rsc_trial(&r) && c.verified && c.resets == 1 && !irq_on);
	assert(rsc_trial(&r) == -EBUSY);

	/* Open gating: UID, enabled, power */
	struct file f = { .private_data = &c.misc };
	uid_ok = false;
	assert(rsc_open(NULL, &f) == -EACCES);
	uid_ok = true;
	assert(rsc_open(NULL, &f) == -EHOSTDOWN);
	c.enabled = true;
	ipe_cg = BIT(5);
	assert(rsc_open(NULL, &f) == -EHOSTDOWN);
	ipe_cg = 0;
	assert(!rsc_open(NULL, &f) && c.users == 1 && c.opens == 1 && irq_on && c.resets == 2);

	/* Validation negative cases */
	struct rsc_config bad = valid_cfg();
	bad.size = 0; assert(rsc_validate_frame(&c, &bad) == -EINVAL && c.bad_addr == 1);
	bad = valid_cfg(); bad.imgi_c_base = 0x40000000; /* firmware region */
	assert(rsc_validate_frame(&c, &bad) == -ERANGE && c.bad_addr == 2);
	bad = valid_cfg(); bad.imgi_p_stride = 100;
	assert(rsc_validate_frame(&c, &bad) == -ERANGE && c.bad_addr == 3);
	bad = valid_cfg(); bad.mvo_base = 0x1030f000; /* overflows 64 KiB */
	assert(rsc_validate_frame(&c, &bad) == -ERANGE && c.bad_addr == 4);
	bad = valid_cfg(); bad.mvi_base = 0x1020f000;
	assert(rsc_validate_frame(&c, &bad) == -ERANGE && c.bad_addr == 5);
	bad = valid_cfg(); bad.bvo_base = 0x1040f000;
	assert(rsc_validate_frame(&c, &bad) == -ERANGE && c.bad_addr == 6);
	bad = valid_cfg(); bad.apli_c_base = 0x1000fff8;
	assert(rsc_validate_frame(&c, &bad) == -ERANGE && c.bad_addr == 7);
	bad = valid_cfg(); bad.apli_p_base = 0x1010fff8;
	assert(rsc_validate_frame(&c, &bad) == -ERANGE && c.bad_addr == 8);

	/* Optional DMA addresses may be zero */
	struct rsc_config opt = valid_cfg();
	opt.mvi_base = opt.bvo_base = opt.apli_c_base = opt.apli_p_base = 0;
	assert(!rsc_validate_frame(&c, &opt));

	/* Multi-frame (2 frames) + pipelined 2nd request (1 frame) */
	struct rsc_config req1_frames[2] = { valid_cfg(), valid_cfg() };
	req1_frames[1].ctrl = 0x202;
	struct rsc_request req1 = { .count = 2, .configs = (uintptr_t)req1_frames };
	assert(!rsc_ioctl(&f, RSC_IOC_ENQUE_REQ, (uintptr_t)&req1));
	assert(c.busy && rsc_regs[0x04 / 4] == 1 && rsc_regs[0x18 / 4] == 0x101 && c.enques == 1);

	struct rsc_config req2_frame = valid_cfg();
	req2_frame.ctrl = 0x303;
	struct rsc_request req2 = { .count = 1, .configs = (uintptr_t)&req2_frame };
	assert(!rsc_ioctl(&f, RSC_IOC_ENQUE_REQ, (uintptr_t)&req2));
	assert(c.enques == 2);

	/* Wait before IRQ -> timeout */
	struct rsc_wait_irq w = { .clear = RSC_IRQ_WAIT_CLEAR, .type = 0, .status = 1, .timeout = 100 };
	assert(rsc_ioctl(&f, RSC_IOC_WAIT_IRQ, (uintptr_t)&w) == -EFAULT && c.timeouts == 1);

	/* Interrupt for req1 frame 0 -> advances to req1 frame 1, not done yet */
	rsc_regs[0x14 / 4] = RSC_INT_ST;
	rsc_regs[0x100 / 4] = 0xaaaa0001;
	assert(rsc_irq_handler(390, &c) == IRQ_HANDLED);
	assert(c.busy && c.frames_done == 1 && c.done_count == 0 && rsc_regs[0x18 / 4] == 0x202);

	/* Interrupt for req1 frame 1 -> completes req1, chains req2 frame 0 */
	rsc_regs[0x14 / 4] = RSC_INT_ST;
	rsc_regs[0x100 / 4] = 0xbbbb0002;
	assert(rsc_irq_handler(390, &c) == IRQ_HANDLED);
	assert(c.busy && c.frames_done == 2 && c.done_count == 1 && c.reqs_done == 1);
	assert(rsc_regs[0x18 / 4] == 0x303);

	/* Wait & deque req1 */
	assert(!rsc_ioctl(&f, RSC_IOC_WAIT_IRQ, (uintptr_t)&w) && c.done_count == 0 && c.waits == 1);
	struct rsc_config out[2] = {};
	struct rsc_request dq = { .configs = (uintptr_t)out };
	assert(!rsc_ioctl(&f, RSC_IOC_DEQUE_REQ, (uintptr_t)&dq) && dq.count == 2);
	assert(out[0].sta_0 == 0xaaaa0001 && out[1].sta_0 == 0xbbbb0002 && c.deques == 1);

	/* Interrupt for req2 frame 0 -> completes req2 and goes idle */
	rsc_regs[0x14 / 4] = RSC_INT_ST;
	rsc_regs[0x100 / 4] = 0xcccc0003;
	assert(rsc_irq_handler(390, &c) == IRQ_HANDLED);
	assert(!c.busy && c.frames_done == 3 && c.done_count == 1 && c.reqs_done == 2);
	assert(!rsc_ioctl(&f, RSC_IOC_WAIT_IRQ, (uintptr_t)&w) && c.done_count == 0);
	memset(out, 0, sizeof(out));
	assert(!rsc_ioctl(&f, RSC_IOC_DEQUE_REQ, (uintptr_t)&dq) && dq.count == 1 && out[0].sta_0 == 0xcccc0003);

	/* Reset while idle succeeds, clear IRQ succeeds */
	assert(!rsc_ioctl(&f, RSC_IOC_RESET, 0) && c.resets == 3);
	struct rsc_clear_irq clr = { .type = 0, .status = 1 };
	assert(!rsc_ioctl(&f, RSC_IOC_CLEAR_IRQ, (uintptr_t)&clr) && c.clears == 1);

	/* Close cleanly */
	assert(!rsc_release(NULL, &f) && !c.users && !irq_on && !cam.fault);

	/* Quiesce with stuck HW sets fault */
	assert(!rsc_open(NULL, &f));
	assert(!rsc_ioctl(&f, RSC_IOC_ENQUE_REQ, (uintptr_t)&req2));
	assert(rsc_quiesce(&c) == -EBUSY && cam.fault);

	puts("RSC ABI, DMA bounds, multi-frame IRQ ring, wait/deque and quiesce safety passed");
	return 0;
}
'''

with tempfile.TemporaryDirectory() as scratch:
    exe = Path(scratch) / 'rsc'
    subprocess.run(
        ['cc', '-std=gnu11', '-Wall', '-Werror', '-O2', '-fsanitize=undefined',
         '-fno-sanitize-recover=all', '-o', exe, '-xc', '-'],
        text=True, input=code, check=True,
    )
    subprocess.run([exe], check=True)
