// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6893 Infrared Blaster (/dev/irtx) using PWM1 (Channel 0 @ 0x11006000)
 * in DMA MEM mode on GPIO135. Always returns GPIO135 to output-low idle
 * after every transmission or error.
 */
#include <linux/cleanup.h>
#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/ioctl.h>
#include <linux/math64.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/uaccess.h>

#define PWM_ENABLE		0x0000
#define PWM1_CON		0x0010
#define PWM1_HDURATION		0x0014
#define PWM1_LDURATION		0x0018
#define PWM1_GDURATION		0x001c
#define PWM1_BUF0_BASE_ADDR	0x0020
#define PWM1_BUF0_SIZE		0x0024
#define PWM1_WAVE_NUM		0x0038
#define PWM1_BUF_BASE_ADDR2	0x004c
#define PWM_INT_ENABLE		0x0200
#define PWM_INT_STATUS		0x0204
#define PWM_INT_ACK		0x0208
#define PWM_CK_26M_SEL		0x0210

#define PWM1_CON_MEM_MODE	0x7e20U /* SRCSEL=MEM (BIT 5), STOP_BITPOS=63 (0x3f<<9), 26MHz /1 */
#define IRTX_CLK_HZ		26000000U
#define IRTX_MAX_BYTES		65536U

#define IRTX_IOC_SET_CARRIER_FREQ	_IOW('R', 0, u32)
#define IRTX_IOC_GET_SOLUTIONS		_IOR('R', 1, u32)
#define IRTX_IOC_SET_DUTY_CYCLE		_IOW('R', 2, u32)
#define IRTX_IOC_SET_IRTX_LED_EN	_IOW('R', 10, u32)

struct chopin_irtx {
	struct device *dev;
	void __iomem *regs;
	struct clk *clk_hclk, *clk_main, *clk_pwm1;
	struct pinctrl *pinctrl;
	struct pinctrl_state *pin_idle, *pin_active;
	struct miscdevice misc;
	struct mutex lock;
	struct completion done;
	u32 carrier_freq;
	u32 duty_cycle;
	u32 opens, ioctls, transmits, irqs, timeouts, errors;
	u32 last_period, last_words;
};

static irqreturn_t chopin_irtx_irq(int irq, void *data)
{
	struct chopin_irtx *ir = data;
	u32 st = readl(ir->regs + PWM_INT_STATUS);

	if (!(st & BIT(0)))
		return IRQ_NONE;
	writel(BIT(0), ir->regs + PWM_INT_ACK);
	WRITE_ONCE(ir->irqs, READ_ONCE(ir->irqs) + 1);
	complete(&ir->done);
	return IRQ_HANDLED;
}

static int chopin_irtx_clks(struct chopin_irtx *ir, bool on)
{
	int rc;

	if (!on) {
		clk_disable_unprepare(ir->clk_pwm1);
		clk_disable_unprepare(ir->clk_main);
		clk_disable_unprepare(ir->clk_hclk);
		return 0;
	}
	rc = clk_prepare_enable(ir->clk_hclk);
	if (rc)
		return rc;
	rc = clk_prepare_enable(ir->clk_main);
	if (rc) {
		clk_disable_unprepare(ir->clk_hclk);
		return rc;
	}
	rc = clk_prepare_enable(ir->clk_pwm1);
	if (rc) {
		clk_disable_unprepare(ir->clk_main);
		clk_disable_unprepare(ir->clk_hclk);
		return rc;
	}
	return 0;
}

static int chopin_irtx_open(struct inode *inode, struct file *file)
{
	struct chopin_irtx *ir = container_of(file->private_data, struct chopin_irtx, misc);

	file->private_data = ir;
	WRITE_ONCE(ir->opens, READ_ONCE(ir->opens) + 1);
	return 0;
}

static long chopin_irtx_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct chopin_irtx *ir = file->private_data;
	u32 val;

	guard(mutex)(&ir->lock);
	ir->ioctls++;
	switch (cmd) {
	case IRTX_IOC_GET_SOLUTIONS:
		/* 1 = PWM-only MEM-mode solution (matches MT6893 ConsumerIR HAL) */
		val = 1;
		return put_user(val, (u32 __user *)arg) ? -EFAULT : 0;
	case IRTX_IOC_SET_CARRIER_FREQ:
		if (get_user(val, (u32 __user *)arg))
			return -EFAULT;
		if (val < 10000 || val > 100000)
			return -EINVAL;
		ir->carrier_freq = val;
		return 0;
	case IRTX_IOC_SET_DUTY_CYCLE: {
		u32 duty;

		if (get_user(val, (u32 __user *)arg))
			return -EFAULT;
		/* Accept either plain percentage (1..99) or stock 4.14 packed (duty<<16)|cycle */
		if (val > 0xffff) {
			u32 cycle = val & 0xffff;

			duty = val >> 16;
			if (!cycle || !duty || duty >= cycle)
				return -EINVAL;
			ir->duty_cycle = clamp_t(u32, DIV_ROUND_CLOSEST(duty * 100U, cycle), 1, 99);
		} else {
			if (!val || val >= 100)
				return -EINVAL;
			ir->duty_cycle = val;
		}
		return 0;
	}
	case IRTX_IOC_SET_IRTX_LED_EN:
		return 0;
	default:
		return -ENOTTY;
	}
}

static ssize_t chopin_irtx_write(struct file *file, const char __user *buf,
				 size_t count, loff_t *ppos)
{
	struct chopin_irtx *ir = file->private_data;
	u32 *kbuf;
	dma_addr_t dma;
	u32 words, data_words, period, val;
	u64 total_us;
	unsigned long timeout;
	int rc;

	if (count < 8 || count > IRTX_MAX_BYTES || (count & 3))
		return -EINVAL;
	words = count / sizeof(u32);
	data_words = words - 1;
	guard(mutex)(&ir->lock);
	kbuf = dma_alloc_coherent(ir->dev, count, &dma, GFP_KERNEL);
	if (!kbuf) {
		ir->errors++;
		return -ENOMEM;
	}
	if (copy_from_user(kbuf, buf, count)) {
		dma_free_coherent(ir->dev, count, kbuf, dma);
		ir->errors++;
		return -EFAULT;
	}
	/* consumerir.common.so appends a trailing total-duration (us) word and
	 * encodes 3 bits per carrier cycle (1/3 duty cycle) at 26 MHz PWM clock.
	 */
	period = DIV_ROUND_CLOSEST(IRTX_CLK_HZ, ir->carrier_freq * 3U);
	if (period < 2)
		period = 2;
	if (period > 0xffff)
		period = 0xffff;
	/* Ensure DMA visibility before starting hardware MEM-mode fetch. */
	wmb();

	rc = chopin_irtx_clks(ir, true);
	if (rc) {
		dma_free_coherent(ir->dev, count, kbuf, dma);
		ir->errors++;
		return rc;
	}

	/* Ensure PWM1 is idle before reconfiguring. */
	val = readl(ir->regs + PWM_ENABLE);
	writel(val & ~BIT(0), ir->regs + PWM_ENABLE);
	writel(BIT(0), ir->regs + PWM_CK_26M_SEL);
	writel(BIT(0), ir->regs + PWM_INT_ACK);
	writel(readl(ir->regs + PWM_INT_ENABLE) | BIT(0), ir->regs + PWM_INT_ENABLE);

	writel(PWM1_CON_MEM_MODE, ir->regs + PWM1_CON);
	writel(period - 1, ir->regs + PWM1_HDURATION);
	writel(period - 1, ir->regs + PWM1_LDURATION);
	writel(0, ir->regs + PWM1_GDURATION);
	writel(lower_32_bits(dma), ir->regs + PWM1_BUF0_BASE_ADDR);
	writel(upper_32_bits(dma) & 0xfU, ir->regs + PWM1_BUF_BASE_ADDR2);
	writel(data_words - 1, ir->regs + PWM1_BUF0_SIZE);
	writel(1, ir->regs + PWM1_WAVE_NUM);

	rc = pinctrl_select_state(ir->pinctrl, ir->pin_active);
	if (rc) {
		writel(readl(ir->regs + PWM_INT_ENABLE) & ~BIT(0), ir->regs + PWM_INT_ENABLE);
		chopin_irtx_clks(ir, false);
		dma_free_coherent(ir->dev, count, kbuf, dma);
		ir->errors++;
		return rc;
	}

	reinit_completion(&ir->done);
	writel(readl(ir->regs + PWM_ENABLE) | BIT(0), ir->regs + PWM_ENABLE);

	total_us = div_u64((u64)data_words * 32ULL * period, 26U);
	timeout = msecs_to_jiffies(clamp_t(u64, div_u64(total_us, 1000U) + 250U, 250U, 4000U));
	if (!wait_for_completion_timeout(&ir->done, timeout)) {
		if (readl(ir->regs + PWM_ENABLE) & BIT(0)) {
			ir->timeouts++;
			rc = -ETIMEDOUT;
		}
	}

	/* Always stop PWM1, mask IRQ, and return GPIO135 to output-low idle. */
	writel(readl(ir->regs + PWM_ENABLE) & ~BIT(0), ir->regs + PWM_ENABLE);
	writel(readl(ir->regs + PWM_INT_ENABLE) & ~BIT(0), ir->regs + PWM_INT_ENABLE);
	writel(BIT(0), ir->regs + PWM_INT_ACK);
	pinctrl_select_state(ir->pinctrl, ir->pin_idle);
	chopin_irtx_clks(ir, false);
	dma_free_coherent(ir->dev, count, kbuf, dma);

	if (rc) {
		ir->errors++;
		return rc;
	}
	ir->transmits++;
	ir->last_period = period;
	ir->last_words = data_words;
	return count;
}

static const struct file_operations chopin_irtx_fops = {
	.owner = THIS_MODULE,
	.open = chopin_irtx_open,
	.write = chopin_irtx_write,
	.unlocked_ioctl = chopin_irtx_ioctl,
	.compat_ioctl = chopin_irtx_ioctl,
};

static ssize_t status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_irtx *ir = dev_get_drvdata(dev);

	return sysfs_emit(buf,
			  "opens=%u ioctls=%u transmits=%u irqs=%u timeouts=%u errors=%u "
			  "freq=%u duty=%u last_period=%u last_words=%u\n",
			  READ_ONCE(ir->opens), READ_ONCE(ir->ioctls),
			  READ_ONCE(ir->transmits), READ_ONCE(ir->irqs),
			  READ_ONCE(ir->timeouts), READ_ONCE(ir->errors),
			  READ_ONCE(ir->carrier_freq), READ_ONCE(ir->duty_cycle),
			  READ_ONCE(ir->last_period), READ_ONCE(ir->last_words));
}
static DEVICE_ATTR_RO(status);

static void chopin_irtx_drop_misc(void *data)
{
	misc_deregister(data);
}

static int chopin_irtx_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct chopin_irtx *ir;
	int irq, rc;

	ir = devm_kzalloc(dev, sizeof(*ir), GFP_KERNEL);
	if (!ir)
		return -ENOMEM;
	ir->dev = dev;
	ir->carrier_freq = 38000;
	ir->duty_cycle = 33;
	mutex_init(&ir->lock);
	init_completion(&ir->done);

	rc = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (rc)
		return rc;
	ir->regs = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(ir->regs))
		return PTR_ERR(ir->regs);

	ir->clk_hclk = devm_clk_get(dev, "hclk");
	if (IS_ERR(ir->clk_hclk))
		return PTR_ERR(ir->clk_hclk);
	ir->clk_pwm1 = devm_clk_get(dev, "pwm1");
	if (IS_ERR(ir->clk_pwm1))
		return PTR_ERR(ir->clk_pwm1);
	ir->clk_main = devm_clk_get(dev, "main");
	if (IS_ERR(ir->clk_main))
		return PTR_ERR(ir->clk_main);

	ir->pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(ir->pinctrl))
		return PTR_ERR(ir->pinctrl);
	ir->pin_idle = pinctrl_lookup_state(ir->pinctrl, "default");
	if (IS_ERR(ir->pin_idle))
		return PTR_ERR(ir->pin_idle);
	ir->pin_active = pinctrl_lookup_state(ir->pinctrl, "active");
	if (IS_ERR(ir->pin_active))
		return PTR_ERR(ir->pin_active);
	rc = pinctrl_select_state(ir->pinctrl, ir->pin_idle);
	if (rc)
		return rc;

	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	rc = devm_request_irq(dev, irq, chopin_irtx_irq, 0, "chopin-irtx", ir);
	if (rc)
		return rc;

	platform_set_drvdata(pdev, ir);
	rc = device_create_file(dev, &dev_attr_status);
	if (rc)
		return rc;

	ir->misc = (struct miscdevice){
		.minor = MISC_DYNAMIC_MINOR,
		.name = "irtx",
		.fops = &chopin_irtx_fops,
		.parent = dev,
		.mode = 0660,
	};
	rc = misc_register(&ir->misc);
	if (rc) {
		device_remove_file(dev, &dev_attr_status);
		return rc;
	}
	return devm_add_action_or_reset(dev, chopin_irtx_drop_misc, &ir->misc);
}

static void chopin_irtx_remove(struct platform_device *pdev)
{
	device_remove_file(&pdev->dev, &dev_attr_status);
}

static const struct of_device_id chopin_irtx_of_match[] = {
	{ .compatible = "xiaomi,chopin-irtx-pwm" },
	{}
};
MODULE_DEVICE_TABLE(of, chopin_irtx_of_match);

static struct platform_driver chopin_irtx_driver = {
	.probe = chopin_irtx_probe,
	.remove = chopin_irtx_remove,
	.driver = {
		.name = "chopin-irtx",
		.of_match_table = chopin_irtx_of_match,
	},
};
module_platform_driver(chopin_irtx_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin MT6893 PWM1 Infrared Blaster (/dev/irtx)");
