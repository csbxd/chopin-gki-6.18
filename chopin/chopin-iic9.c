// SPDX-License-Identifier: GPL-2.0-only
// K10A I2C2, 4, 8 and 9 are shared with a camera microcontroller. Use the AP channel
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
	u32 index;
	u16 hint;
	bool camera, pattern, configured;
};

#include "chopin-sensor-standby.h"
#include "chopin-ov-modes.h"

/* Both the bus and the mode driver use the same pinned tables. Only
 * exposure, gain and frame length need variable sensor register values.
 * A stream-on consumes the immediately preceding pattern readback.
 */
static bool sensor_control(struct chopin_iic9 *iic, int slot, u32 word)
{
	u32 reg = word >> 8;
	u8 value = word;
	int i, j;

	if (slot == 2) {
		/* GC02M1 (8-bit reg): page, stream, pattern, exposure, gain. */
		if (reg == 0xfe)
			return value == 0x00 || value == 0x01;
		if (reg == 0x3e)
			return !value || (value == 0x90 && iic->pattern);
		if (reg == 0x8c)
			return word == ov_chart_words[2] || word == ov_live_words[2];
		return reg == 0x03 || reg == 0x04 || reg == 0x41 || reg == 0x42 ||
		       reg == 0xb1 || reg == 0xb2 || reg == 0xb6;
	}
	if (slot == 3) {
		/* IMX355 (16-bit reg): stream, pattern, group hold, exposure, gain, modes. */
		if (reg == 0x0100)
			return !value || (value == 1 && iic->pattern);
		if (reg == 0x0601)
			return word == ov_chart_words[3] || word == ov_live_words[3];
		if (reg == 0x0104)
			return value <= 1;
		if (reg == 0x0202 || reg == 0x0203 || reg == 0x0204 || reg == 0x0205 ||
		    reg == 0x0340 || reg == 0x0341 || (reg == 0x3060 && !value))
			return true;
		for (i = 0; i < ARRAY_SIZE(ov_modes[3]); i++) {
			const struct ov_table *mode = &ov_modes[3][i];

			for (j = 0; j < mode->count; j++)
				if (word == mode->regs[j])
					return true;
		}
		return false;
	}
	if (slot > 1)
		return false;
	if (reg == 0x0100)
		return !value || (value == 1 && iic->pattern);
	if (reg == (ov_chart_words[slot] >> 8))
		return word == ov_chart_words[slot] || word == ov_live_words[slot];
	if (reg == 0x3208)
		return value == 0 || value == 0x10 || value == 0xa0 ||
		       (!slot && (value == 1 || value == 0x11 || value == 0xa1));
	if ((reg >= 0x3500 && reg <= 0x3502) || (reg >= 0x3508 && reg <= 0x350c) ||
	    reg == 0x380e || reg == 0x380f || (reg == 0x3840 && !slot))
		return true;
	for (i = 0; i < ARRAY_SIZE(ov_modes[slot]); i++) {
		const struct ov_table *mode = &ov_modes[slot][i];

		for (j = 0; j < mode->count; j++)
			if (word == mode->regs[j])
				return true;
	}
	return false;
}

static bool standby_message(struct chopin_iic9 *iic, struct i2c_msg *m, int n)
{
	const u32 *table;
	u32 word;
	int i, count, slot;

	if (!iic->camera || n != 1)
		return false;
	if (iic->index == 2 && m->addr == 0x10 && m->len == 3) {
		slot = 0;
		word = (m->buf[0] << 16) | (m->buf[1] << 8) | m->buf[2];
		/* PDC goes to the sensor's volatile calibration bank. */
		if ((word >> 8) >= 0x5f80 && (word >> 8) < (0x5f80 + 720))
			return true;
		table = init_ov64b40sunny;
		count = ARRAY_SIZE(init_ov64b40sunny);
	} else if (iic->index == 4 && m->addr == 0x10 && m->len == 3) {
		slot = 1;
		word = (m->buf[0] << 16) | (m->buf[1] << 8) | m->buf[2];
		table = init_ov16a1qofilm;
		count = ARRAY_SIZE(init_ov16a1qofilm);
	} else if (iic->index == 8 && m->addr == 0x37 && m->len == 2) {
		slot = 2;
		word = (m->buf[0] << 8) | m->buf[1];
		table = init_gc02m1sunny;
		count = ARRAY_SIZE(init_gc02m1sunny);
	} else if (iic->index == 8 && m->addr == 0x1a && m->len == 3) {
		slot = 3;
		word = (m->buf[0] << 16) | (m->buf[1] << 8) | m->buf[2];
		table = init_imx355sunny;
		count = ARRAY_SIZE(init_imx355sunny);
	} else {
		return false;
	}
	if (sensor_control(iic, slot, word))
		return true;
	/* Sequential init tables are written in index order: O(1) fast-path check. */
	if (iic->hint < count && table[iic->hint] == word) {
		iic->hint = (iic->hint + 1 < count) ? iic->hint + 1 : 0;
		return true;
	}
	if (iic->hint + 1 < count && table[iic->hint + 1] == word) {
		iic->hint = (iic->hint + 2 < count) ? iic->hint + 2 : 0;
		return true;
	}
	for (i = 0; i < count; i++) {
		if (table[i] == word) {
			iic->hint = (i + 1 < count) ? i + 1 : 0;
			return true;
		}
	}
	return false;
}

/* Only a 16-bit address followed by a short read is allowed for a
 * calibration EEPROM. Never send a data byte after the address.
 */
static bool cal_message(struct chopin_iic9 *iic, struct i2c_msg *m, int n)
{
	if (!iic->camera || n != 2 || m->len != 2 || !m[1].len || m[1].len > 4 ||
	    (m->buf[0] * 256U + m->buf[1]) + m[1].len > 16384)
		return false;
	if (iic->index == 2 || iic->index == 4)
		return m->addr == 0x51;
	return iic->index == 8 && (m->addr == 0x52 || m->addr == 0x50);
}

/* No generic command interface. The existing AW8697 retains its normal
 * byte operations. Sensor reads are limited to ID, timing and pattern.
 */
static bool camera_message(struct chopin_iic9 *iic, struct i2c_msg *m, int n)
{
	u8 *p = m->buf;

	if (!iic->camera)
		return false;
	if (iic->index == 9 && m->addr == 0x28) {
		if (m->len != (n == 2 ? 1 : 2))
			return false;
		/* Never write 0x04 (WL2 LDO1 display rail). Allow LDO0/2/3 and enable. */
		if (p[0] == 0x03 || p[0] == 0x05 || p[0] == 0x06 || p[0] == 0x0e)
			return true;
		return n == 2 && p[0] == 0x04;
	}
	if (iic->index == 2 && m->addr == 0x0c) {
		/* DW9800VAF main camera VCM: init registers, 10-bit DAC and readback. */
		if (n == 1 && m->len == 2)
			return p[0] == 0x02 || p[0] == 0x06 || p[0] == 0x07 || p[0] == 0x10;
		if (n == 1 && m->len == 3)
			return p[0] == 0x03 && p[1] <= 3;
		if (n == 2 && m->len == 1 && m[1].len == 1)
			return p[0] == 0x02 || p[0] == 0x03 || p[0] == 0x04 ||
			       p[0] == 0x06 || p[0] == 0x07 || p[0] == 0x10;
		return false;
	}
	if (n != 2)
		return false;
	if (iic->index == 2 || iic->index == 4)
		return m->addr == 0x10 && m->len == 2 &&
		       ((p[0] == 0x30 && (p[1] == 0x0b || p[1] == 0x0c)) ||
			(p[0] == 0x01 && p[1] == 0) ||
			(p[0] == 0x50 && p[1] == (u8)(ov_chart_words[iic->index == 4] >> 8)) ||
			(p[0] == 0x38 && p[1] >= 8 && p[1] <= 15));
	if (iic->index == 8 && m->addr == 0x37)
		return m->len == 1 && (p[0] == 0xf0 || p[0] == 0xf1 || p[0] == 0x3e ||
				       p[0] == 0x8c || p[0] == 0xfe);
	if (iic->index == 8 && m->addr == 0x1a)
		return m->len == 2 &&
		       ((!p[0] && (p[1] == 0x16 || p[1] == 0x17)) ||
			(p[0] == 0x01 && !p[1]) ||
			(p[0] == 0x06 && p[1] == 0x01) ||
			(p[0] == 0x03 && (p[1] == 0x40 || p[1] == 0x41 ||
					  (p[1] >= 0x4c && p[1] <= 0x4f))));
	return false;
}

static int iic9_xfer(struct i2c_adapter *bus, struct i2c_msg *m, int n)
{
	struct chopin_iic9 *iic = i2c_get_adapdata(bus);
	void __iomem *ap = iic->ap;
	bool keep_pattern = false;
	u16 status;
	int ret, i;

	if (n < 1 || n > 2 || m[0].flags & ~I2C_M_DMA_SAFE || !m[0].buf ||
	    !m[0].len || m[0].len > 3)
		return -EOPNOTSUPP;
	if (n == 2 && (m[1].addr != m[0].addr || !m[1].buf ||
		       (m[1].flags & ~I2C_M_DMA_SAFE) != I2C_M_RD))
		return -EOPNOTSUPP;
	if (!standby_message(iic, m, n) && !cal_message(iic, m, n) &&
	    ((n == 2 && m[1].len != 1 &&
	      !(iic->index == 9 && m[0].addr == 0x65 && m[1].len == 2)) ||
	     (!(iic->index == 9 &&
		(m[0].addr == 0x5a || m[0].addr == 0x42 || m[0].addr == 0x65) &&
		m[0].len == (n == 2 ? 1 : 2)) &&
	      !camera_message(iic, m, n))))
		return -EOPNOTSUPP;
	/* Preserve GC02M1 page-0 switch immediately after reading page-1 pattern reg 0x8c. */
	if (iic->pattern && iic->index == 8 && n == 1 && m[0].addr == 0x37 &&
	    m[0].len == 2 && m[0].buf[0] == 0xfe && !m[0].buf[1])
		keep_pattern = true;
	iic->pattern = keep_pattern;
	ret = clk_enable(iic->clk);
	if (ret)
		return ret;
	if (readw(ap + START) & 1) {
		ret = -EBUSY;
		goto out;
	}
	/* Match stock 4.14 speeds: I2C2 (OV64B40 main + AF) at 975 kHz (div 2, 32 steps),
	 * I2C4/I2C8/I2C9 at 390 kHz (div 5, 32 steps). Configure static timing registers
	 * once per controller to cut MMIO overhead across ~2500 sensor init writes.
	 */
	if (!iic->configured) {
		writew(0, ap + IRQ_MASK);
		writew(iic->index == 2 ? 0x0101 : 0x0404, ap + DIVIDER);
		writew(0x001f, ap + TIMING);
		writew(0x001f, ap + LTIMING);
		writew(0, ap + HS);
		writew(3, ap + IO_CFG);
		writew(0x1800, ap + EXT);
		writew(2, ap + DELAY);
		iic->configured = true;
	}
	writew(n == 2 ? CTRL_WRRD : CTRL_WRITE, ap + CONTROL);
	writew(m[0].addr << 1, ap + TARGET);
	writew(0x1ff, ap + STATUS);
	writew(BIT(2) | BIT(0), ap + FIFO_CLR);
	writew(m[0].len, ap + TX_LEN);
	writew(n == 2 ? m[1].len : 0, ap + RX_LEN);
	writew(n, ap + COUNT);
	for (i = 0; i < m[0].len; ++i)
		writeb(m[0].buf[i], ap + DATA);
	writew(1, ap + START);
	ret = readw_poll_timeout_atomic(ap + STATUS, status, status & (XFER_ERR | COMPLETE),
					2, 200);
	if (ret)
		ret = readw_poll_timeout(ap + STATUS, status, status & (XFER_ERR | COMPLETE),
					 20, 25000);
	if (ret || status & XFER_ERR) {
		dev_err_ratelimited(&bus->dev, "AP transfer status=%x start=%x\n",
				    status, readw(ap + START));
		ret = ret ?: -EREMOTEIO;
	} else {
		if (n == 2)
			for (i = 0; i < m[1].len; ++i)
				m[1].buf[i] = readb(ap + DATA);
		if (n == 2 && m[1].len == 1) {
			if ((iic->index == 2 || iic->index == 4) &&
			    m->addr == 0x10 && m->len == 2) {
				int s = iic->index == 4;
				u32 seen = (m->buf[0] << 16) | (m->buf[1] << 8) | m[1].buf[0];

				if (seen == ov_chart_words[s] || seen == ov_live_words[s])
					iic->pattern = true;
			} else if (iic->index == 8 && m->addr == 0x37 && m->len == 1) {
				u32 seen = (m->buf[0] << 8) | m[1].buf[0];

				if (seen == ov_chart_words[2] || seen == ov_live_words[2])
					iic->pattern = true;
			} else if (iic->index == 8 && m->addr == 0x1a && m->len == 2) {
				u32 seen = (m->buf[0] << 16) | (m->buf[1] << 8) | m[1].buf[0];

				if (seen == ov_chart_words[3] || seen == ov_live_words[3])
					iic->pattern = true;
			}
		}
		ret = n;
	}
	writew(status, ap + STATUS);
out:
	clk_disable(iic->clk);
	return ret;
}

static u32 iic9_caps(struct i2c_adapter *adap)
{
	return I2C_FUNC_I2C | I2C_FUNC_SMBUS_BYTE_DATA | I2C_FUNC_SMBUS_WORD_DATA;
}

static const struct i2c_algorithm iic9_algo = {
	.xfer = iic9_xfer,
	.functionality = iic9_caps,
};
static const struct i2c_adapter_quirks iic9_quirks = {
	.flags = I2C_AQ_COMB_WRITE_THEN_READ,
	.max_num_msgs = 2, .max_write_len = 3, .max_read_len = 4,
	.max_comb_1st_msg_len = 2, .max_comb_2nd_msg_len = 4,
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
	if (!res || resource_size(res) != 0x1000)
		return -EINVAL;
	iic = devm_kzalloc(dev, sizeof(*iic), GFP_KERNEL);
	if (!iic)
		return -ENOMEM;
	iic->camera = of_property_read_bool(dev->of_node, "xiaomi,chopin-camera-id");
	switch (res->start) {
	case 0x11cb1000:
		iic->index = 9;
		break;
	case 0x11d01000:
		iic->index = 2;
		break;
	case 0x11d02000:
		iic->index = 4;
		break;
	case 0x11d04000:
		iic->index = 8;
		break;
	default:
		return -ENODEV;
	}
	if (iic->index != 9 && !iic->camera)
		return -EINVAL;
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
	if (iic->index == 9)
		strscpy(iic->bus.name, "chopin-iic9-haptics", sizeof(iic->bus.name));
	else
		snprintf(iic->bus.name, sizeof(iic->bus.name), "chopin-camera-iic%u-ap", iic->index);
	i2c_set_adapdata(&iic->bus, iic);
	return devm_i2c_add_adapter(dev, &iic->bus);
}

static const struct of_device_id iic9_of[] = {
	{ .compatible = "xiaomi,chopin-iic9-ap" },
	{ .compatible = "xiaomi,chopin-camera-iic-ap" },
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
MODULE_DESCRIPTION("Chopin MT6893 AP-channel haptics and camera identification");
