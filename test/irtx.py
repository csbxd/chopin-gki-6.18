"""Verify MT6893 /dev/irtx ABI, PWM1 MEM-mode registers, IRQ completion, and LED-idle cleanup."""
from pathlib import Path
import subprocess, tempfile

root = Path(__file__).resolve().parents[1]
src = (root / "chopin/chopin-irtx.c").read_text()
body = src[src.index("#define PWM_ENABLE"):src.index("static ssize_t status_show")]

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
typedef uint64_t dma_addr_t;
typedef int irqreturn_t;
typedef long loff_t;

#define __user
#define __iomem
#define THIS_MODULE NULL
#define GFP_KERNEL 0
#define IRQ_NONE 0
#define IRQ_HANDLED 1
#define BIT(n) (1U << (n))
#define READ_ONCE(x) (*(volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) (*(volatile __typeof__(x) *)&(x) = (v))
#define lower_32_bits(x) ((u32)(x))
#define upper_32_bits(x) ((u32)((x) >> 32))
#define DIV_ROUND_CLOSEST(x, d) (((x) + ((d) / 2)) / (d))
#define div_u64(n, d) ((n) / (d))
#define clamp_t(t, v, lo, hi) ((t)(v) < (t)(lo) ? (t)(lo) : ((t)(v) > (t)(hi) ? (t)(hi) : (t)(v)))
#define msecs_to_jiffies(m) (m)
#define wmb() do {} while (0)
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#define guard(x) (void)
#define mutex(m) (m)

struct device { int id; };
struct inode { int id; };
struct clk { int on; };
struct pinctrl { int active; };
struct pinctrl_state { int val; };
struct mutex { int v; };
struct completion { int done; };
struct file { void *private_data; };
struct file_operations {
	void *owner;
	int (*open)(struct inode *, struct file *);
	ssize_t (*write)(struct file *, const char *, size_t, loff_t *);
	long (*unlocked_ioctl)(struct file *, unsigned int, unsigned long);
	long (*compat_ioctl)(struct file *, unsigned int, unsigned long);
};
struct miscdevice {
	int minor;
	const char *name;
	const struct file_operations *fops;
	struct device *parent;
	unsigned short mode;
};

static int clk_prepare_enable(struct clk *c) { c->on++; return 0; }
static void clk_disable_unprepare(struct clk *c) { assert(c->on > 0); c->on--; }
static int pinctrl_select_state(struct pinctrl *p, struct pinctrl_state *s) { p->active = s->val; return 0; }
static void reinit_completion(struct completion *c) { c->done = 0; }
static void complete(struct completion *c) { c->done = 1; }
static int copy_from_user(void *d, const void *s, size_t n) { memcpy(d, s, n); return 0; }
#define get_user(v, p) ({ (v) = *(p); 0; })
#define put_user(v, p) ({ *(p) = (v); 0; })

static u32 pwm_regs[256];
static bool stall_hw;
static struct chopin_irtx *g_ir;
static irqreturn_t chopin_irtx_irq(int irq, void *data);

static u32 readl(const void *p) { return *(const u32 *)p; }
static void writel(u32 v, void *p)
{
	*(u32 *)p = v;
	if (p == &pwm_regs[0x0000 / 4] && (v & 1)) {
		if (!stall_hw) {
			pwm_regs[0x0204 / 4] |= 1;
			chopin_irtx_irq(210, g_ir);
			pwm_regs[0x0000 / 4] &= ~1U;
		}
	} else if (p == &pwm_regs[0x0208 / 4] && (v & 1)) {
		pwm_regs[0x0204 / 4] &= ~1U;
	}
}

static unsigned long wait_for_completion_timeout(struct completion *c, unsigned long t)
{
	return c->done ? t : 0;
}

static void *dma_alloc_coherent(struct device *d, size_t n, dma_addr_t *dma, int f)
{
	(void)d; (void)f;
	*dma = 0xf3cd5000ULL;
	return calloc(1, n);
}
static void dma_free_coherent(struct device *d, size_t n, void *p, dma_addr_t dma)
{
	(void)d; (void)n; (void)dma;
	free(p);
}
''' + body + r'''
int main(void)
{
	struct device dev = { .id = 1 };
	struct clk hclk = {}, main_clk = {}, pwm1 = {};
	struct pinctrl pc = { .active = 0 };
	struct pinctrl_state idle = { .val = 0 }, active = { .val = 1 };
	struct chopin_irtx ir = {
		.dev = &dev, .regs = pwm_regs,
		.clk_hclk = &hclk, .clk_main = &main_clk, .clk_pwm1 = &pwm1,
		.pinctrl = &pc, .pin_idle = &idle, .pin_active = &active,
		.carrier_freq = 38000, .duty_cycle = 33,
	};
	struct inode ino = {};
	struct file f = { .private_data = &ir.misc };
	u32 val = 0;

	g_ir = &ir;
	_Static_assert(IRTX_IOC_SET_CARRIER_FREQ == 0x40045200U, "freq ioctl");
	_Static_assert(IRTX_IOC_GET_SOLUTIONS == 0x80045201U, "sol ioctl");
	_Static_assert(IRTX_IOC_SET_DUTY_CYCLE == 0x40045202U, "duty ioctl");

	assert(!chopin_irtx_open(&ino, &f) && ir.opens == 1);
	assert(!chopin_irtx_ioctl(&f, IRTX_IOC_GET_SOLUTIONS, (unsigned long)&val) && val == 1);
	val = 38000;
	assert(!chopin_irtx_ioctl(&f, IRTX_IOC_SET_CARRIER_FREQ, (unsigned long)&val));
	val = 5000;
	assert(chopin_irtx_ioctl(&f, IRTX_IOC_SET_CARRIER_FREQ, (unsigned long)&val) == -EINVAL);
	val = 33;
	assert(!chopin_irtx_ioctl(&f, IRTX_IOC_SET_DUTY_CYCLE, (unsigned long)&val));
	val = 0;
	assert(chopin_irtx_ioctl(&f, IRTX_IOC_SET_DUTY_CYCLE, (unsigned long)&val) == -EINVAL);
	assert(chopin_irtx_ioctl(&f, _IO('R', 99), 0) == -ENOTTY);

	/* Valid 5-word (4 bitstream + trailing total_us=1000) @ 38kHz -> period=228 (0xe3+1) */
	u32 payload[5] = { 0xaaaaaaaa, 0x55555555, 0x11111111, 0x00000000, 1000 };
	assert(chopin_irtx_write(&f, (const char *)payload, 4, NULL) == -EINVAL);
	assert(chopin_irtx_write(&f, (const char *)payload, 9, NULL) == -EINVAL);

	assert(chopin_irtx_write(&f, (const char *)payload, sizeof(payload), NULL) == sizeof(payload));
	assert(pwm_regs[PWM1_CON / 4] == 0x7e20);
	assert(pwm_regs[PWM1_HDURATION / 4] == 227);
	assert(pwm_regs[PWM1_LDURATION / 4] == 227);
	assert(ir.last_period == 228 && ir.last_words == 4);
	assert(pwm_regs[PWM1_BUF0_BASE_ADDR / 4] == 0xf3cd5000U);
	assert(pwm_regs[PWM1_BUF_BASE_ADDR2 / 4] == 0);
	assert(pwm_regs[PWM1_BUF0_SIZE / 4] == 3);
	assert(pwm_regs[PWM1_WAVE_NUM / 4] == 1);
	assert(pwm_regs[PWM_CK_26M_SEL / 4] == 1);
	assert(!(pwm_regs[PWM_ENABLE / 4] & 1) && !(pwm_regs[PWM_INT_ENABLE / 4] & 1));
	assert(pc.active == 0 && !hclk.on && !main_clk.on && !pwm1.on);
	assert(ir.transmits == 1 && ir.irqs == 1 && !ir.timeouts && !ir.errors);

	/* Timeout must still stop PWM, turn LED off, and disable clocks */
	stall_hw = true;
	assert(chopin_irtx_write(&f, (const char *)payload, sizeof(payload), NULL) == -ETIMEDOUT);
	assert(!(pwm_regs[PWM_ENABLE / 4] & 1) && pc.active == 0);
	assert(!hclk.on && !main_clk.on && !pwm1.on);
	assert(ir.timeouts == 1 && ir.errors == 1);
	(void)chopin_irtx_fops;
	puts("chopin-irtx ABI, PWM1 MEM-mode registers, IRQ completion, and LED-idle cleanup passed");
	return 0;
}
'''

with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / "irtx"
    subprocess.run(["cc", "-O2", "-Wall", "-Werror", "-fsanitize=undefined",
                    "-fno-sanitize-recover=all", "-o", str(exe), "-xc", "-"],
                   input=code, text=True, check=True)
    subprocess.run([str(exe)], check=True)
