// SPDX-License-Identifier: GPL-2.0-only
// K10A I2C9 is shared with a camera microcontroller. Use the AP channel
// only. Never reset the shared block, claim the CCU channel or touch DMA.
#include <linux/clk.h>
#include <linux/i2c.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#define DATA		0x00
#define TARGET		0x04
#define IRQ_MASK	0x08
#define STATUS		0x0c
#define CONTROL		0x10
#define TX_LEN		0x14
#define COUNT		0x18
#define DELAY		0x1c
#define TIMING		0x20
#define START		0x24
#define EXT		0x28
#define LTIMING		0x2c
#define HS		0x30
#define IO_CFG		0x34
#define FIFO_CLR	0x38
#define RX_LEN		0x44
#define DIVIDER		0x48
#define COMPLETE	BIT(0)
#define XFER_ERR	(BIT(8) | BIT(5) | BIT(3) | BIT(2) | BIT(1))
#define CTRL_WRITE	(BIT(5) | BIT(3))
#define CTRL_WRRD	(CTRL_WRITE | BIT(4) | BIT(1))

struct chopin_iic9 {
	struct i2c_adapter bus;
	struct clk *clk;
	void __iomem *ap;
};

static int iic9_xfer(struct i2c_adapter *bus, struct i2c_msg *m, int n)
{
	struct chopin_iic9 *iic = i2c_get_adapdata(bus);
	void __iomem *ap = iic->ap;
	u16 status;
	int ret;

	if (n < 1 || n > 2 || m[0].addr != 0x5a || m[0].flags & ~I2C_M_DMA_SAFE ||
	    !m[0].buf || m[0].len != (n == 2 ? 1 : 2))
		return -EOPNOTSUPP;
	if (n == 2 && (m[1].addr != 0x5a || !m[1].buf || m[1].len != 1 ||
		       (m[1].flags & ~I2C_M_DMA_SAFE) != I2C_M_RD))
		return -EOPNOTSUPP;
	ret = clk_enable(iic->clk);
	if (ret)
		return ret;
	if (readw(ap + START) & 1) {
		ret = -EBUSY;
		goto out;
	}
	/* Divider 5, 32 steps per half cycle, at most 390 kHz. */
	writew(0, ap + IRQ_MASK);
	writew(0x0404, ap + DIVIDER);
	writew(0x001f, ap + TIMING);
	writew(0x001f, ap + LTIMING);
	writew(0, ap + HS);
	writew(3, ap + IO_CFG);
	writew(0x1800, ap + EXT);
	writew(2, ap + DELAY);
	writew(n == 2 ? CTRL_WRRD : CTRL_WRITE, ap + CONTROL);
	writew(m[0].addr << 1, ap + TARGET);
	writew(0x1ff, ap + STATUS);
	writew(BIT(2) | BIT(0), ap + FIFO_CLR);
	writew(m[0].len, ap + TX_LEN);
	writew(n == 2, ap + RX_LEN);
	writew(n, ap + COUNT);
	writeb(m[0].buf[0], ap + DATA);
	if (n == 1)
		writeb(m[0].buf[1], ap + DATA);
	writew(1, ap + START);
	ret = readw_poll_timeout(ap + STATUS, status, status & (XFER_ERR | COMPLETE),
				 12, 25000);
	if (ret || status & XFER_ERR) {
		dev_err_ratelimited(&bus->dev, "AP transfer status=%x start=%x\n",
				    status, readw(ap + START));
		ret = ret ?: -EREMOTEIO;
	} else {
		if (n == 2)
			m[1].buf[0] = readb(ap + DATA);
		ret = n;
	}
	writew(status, ap + STATUS);
out:
	clk_disable(iic->clk);
	return ret;
}

static u32 iic9_caps(struct i2c_adapter *adap)
{
	return I2C_FUNC_I2C | I2C_FUNC_SMBUS_BYTE_DATA;
}

static const struct i2c_algorithm iic9_algo = {
	.xfer = iic9_xfer,
	.functionality = iic9_caps,
};
static const struct i2c_adapter_quirks iic9_quirks = {
	.flags = I2C_AQ_COMB_WRITE_THEN_READ,
	.max_num_msgs = 2, .max_write_len = 2, .max_read_len = 1,
	.max_comb_1st_msg_len = 1, .max_comb_2nd_msg_len = 1,
};

static void iic9_unprepare(void *clock)
{
	clk_unprepare(clock);
}

static int iic9_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct chopin_iic9 *iic;
	struct resource *res;
	void __iomem *base;
	u32 offset;
	int ret;

	if (of_property_read_u32(dev->of_node, "ch_offset_default", &offset) || offset != 0x100)
		return -EINVAL;
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res || res->start != 0x11cb1000 || resource_size(res) != 0x1000)
		return -EINVAL;
	iic = devm_kzalloc(dev, sizeof(*iic), GFP_KERNEL);
	if (!iic)
		return -ENOMEM;
	base = devm_ioremap_resource(dev, res);
	if (IS_ERR(base))
		return PTR_ERR(base);
	iic->ap = base + offset;
	iic->clk = devm_clk_get(dev, "main");
	if (IS_ERR(iic->clk))
		return dev_err_probe(dev, PTR_ERR(iic->clk), "IIC9 clock\n");
	ret = clk_prepare(iic->clk);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, iic9_unprepare, iic->clk);
	if (ret)
		return ret;
	iic->bus.owner = THIS_MODULE;
	iic->bus.algo = &iic9_algo;
	iic->bus.quirks = &iic9_quirks;
	iic->bus.dev.parent = dev;
	iic->bus.dev.of_node = dev->of_node;
	strscpy(iic->bus.name, "chopin-iic9-haptics", sizeof(iic->bus.name));
	i2c_set_adapdata(&iic->bus, iic);
	return devm_i2c_add_adapter(dev, &iic->bus);
}

static const struct of_device_id iic9_of[] = {
	{ .compatible = "xiaomi,chopin-iic9-ap" },
	{}
};
MODULE_DEVICE_TABLE(of, iic9_of);

static struct platform_driver iic9_driver = {
	.probe = iic9_probe,
	.driver = {
		.name = "chopin-iic9",
		.of_match_table = iic9_of,
	},
};
module_platform_driver(iic9_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin MT6893 IIC9 AP channel haptics transport");
