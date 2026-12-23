// SPDX-License-Identifier: GPL-2.0-only
/*
 * BQ27Z561 telemetry and dual charge-pump control on chopin.  This optional profile owns I2C0
 * exclusively.  Use short FIFO transactions, never point APDMA at memory.
 * Register definitions follow i2c-mt65xx v2 and the board's bq27z561_fg.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/leds.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/power_supply.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>
#include "chopin-bl-remap.h"

#define DATA_PORT	0x00
#define SLAVE_ADDR	0x04
#define INTR_MASK	0x08
#define INTR_STAT	0x0c
#define CONTROL		0x10
#define TX_LEN		0x14
#define TRANS_LEN	0x18
#define DELAY_LEN	0x1c
#define TIMING		0x20
#define START		0x24
#define EXT_CONF	0x28
#define LTIMING		0x2c
#define HIGH_SPEED	0x30
#define IO_CONFIG	0x34
#define FIFO_CLR	0x38
#define RX_LEN		0x44
#define CLOCK_DIV	0x48
#define SOFTRESET	0x50
#define FIFO_STAT	0xf4

#define COMPLETE	BIT(0)
#define XFER_ERR	(BIT(8) | BIT(5) | BIT(3) | BIT(2) | BIT(1))
#define CTRL_WRRD	(BIT(5) | BIT(4) | BIT(3) | BIT(1))
#define FG_ADDR		0x55
#define XM350_ADDR	0x35
#define BQ_SLAVE_ADDR	0x66
#define FG_FULL		BIT(5)

enum fg_field {
	FG_TEMP, FG_VOLT, FG_STATUS, FG_CURRENT, FG_LEFT, FG_CAPACITY,
	FG_AVERAGE, FG_CYCLES, FG_SOC, FG_COUNT
};

static const u8 fg_reg[FG_COUNT] = {
	[FG_TEMP] = 0x06, [FG_VOLT] = 0x08, [FG_STATUS] = 0x0a,
	[FG_CURRENT] = 0x0c, [FG_LEFT] = 0x10, [FG_CAPACITY] = 0x12,
	[FG_AVERAGE] = 0x14, [FG_CYCLES] = 0x2a, [FG_SOC] = 0x2c,
};

struct chopin_gauge {
	struct device *dev;
	void __iomem *base;
	struct clk *clk;
	struct power_supply *psy;
	struct power_supply *bms_psy;
	struct power_supply *xm350_psy;
	struct power_supply *bq_slave_psy;
	struct delayed_work refresh;
	struct mutex lock;
	u16 words[FG_COUNT];
	u16 last_notified[FG_COUNT];
	unsigned long last_notify_jiffies;
	u32 design_uah;
	bool valid;
	bool has_notified;
	bool digest_valid, digest_read, authenticated;
	u8 digest[32];
	bool xm350_present;
	bool hvdcp, qc_requested, slave_valid;
	u8 xm350_chgt;
	int xm350_vin;
	u8 xm350_ver;
	bool bq_slave_present;
	u8 bq_slave_part;
	u8 bq_slave_ctrl;
	int bq_slave_vbus_mv;
	int bq_slave_ibus_ma;
	int bq_slave_vbat_mv;
	int bq_slave_tdie_dc;
};

static int chopin_fifo_prepare(void __iomem *b)
{
	if (readw(b + START) & 1)
		return -EBUSY;

	/* Divisor five, two samples of 64 steps per half cycle. Open drain. */
	writew(0, b + INTR_MASK);
	writew(0x0404, b + CLOCK_DIV);
	writew(0x013f, b + TIMING);
	writew(0x007f, b + LTIMING);
	writew(0, b + HIGH_SPEED);
	writew(3, b + IO_CONFIG);
	writew(0x8001, b + EXT_CONF);
	writew(2, b + DELAY_LEN);
	return 0;
}

static int chopin_fifo_read(struct device *dev, void __iomem *b, u8 addr,
			    u8 selector, bool wide, u16 *word)
{
	u16 status, low;
	int ret = chopin_fifo_prepare(b);

	if (ret)
		return ret;
	writew(CTRL_WRRD, b + CONTROL);
	writew(addr << 1, b + SLAVE_ADDR);
	writew(0x1ff, b + INTR_STAT);
	writew(1, b + FIFO_CLR);
	writew(1, b + TX_LEN);
	writew(wide ? 2 : 1, b + RX_LEN);
	writew(2, b + TRANS_LEN);
	/* The only transmitted byte is a standard measurement selector. */
	writeb(selector, b + DATA_PORT);
	writew(1, b + START);
	ret = readw_poll_timeout(b + INTR_STAT, status,
				 status & (XFER_ERR | COMPLETE), 15, 30000);
	if (ret || (status & XFER_ERR)) {
		dev_err_ratelimited(dev, "read %02x status=%x start=%x fifo=%x\n",
				    selector, status, readw(b + START),
				    readw(b + FIFO_STAT));
		writew(1, b + SOFTRESET);
		return ret ?: -EREMOTEIO;
	}
	low = readb(b + DATA_PORT);
	*word = wide ? low | (readb(b + DATA_PORT) << 8) : low;
	writew(status, b + INTR_STAT);
	return 0;
}

static int read_measurement(struct chopin_gauge *fg, enum fg_field field, u16 *word)
{
	return chopin_fifo_read(fg->dev, fg->base, FG_ADDR, fg_reg[field], true, word);
}

static int chopin_fifo_write8(struct device *dev, void __iomem *b, u8 addr, u8 reg, u8 val)
{
	u16 status;
	int ret = chopin_fifo_prepare(b);

	if (ret)
		return ret;
	writew(BIT(5) | BIT(3), b + CONTROL);
	writew(addr << 1, b + SLAVE_ADDR);
	writew(0x1ff, b + INTR_STAT);
	writew(1, b + FIFO_CLR);
	writew(2, b + TX_LEN);
	writew(0, b + RX_LEN);
	writew(1, b + TRANS_LEN);
	writeb(reg, b + DATA_PORT);
	writeb(val, b + DATA_PORT);
	writew(1, b + START);
	ret = readw_poll_timeout(b + INTR_STAT, status,
				 status & (XFER_ERR | COMPLETE), 15, 30000);
	if (ret || (status & XFER_ERR)) {
		writew(1, b + SOFTRESET);
		return ret ?: -EREMOTEIO;
	}
	writew(status, b + INTR_STAT);
	return 0;
}

/* Board modules load battery first. Keep one implementation of the ADC,
 * protection and shutdown sequence for both buses. The optional I2C9
 * driver lends its client until remove, serialized by power_lock.
 */
static DEFINE_MUTEX(power_lock);
static struct chopin_gauge *gauge;
static struct i2c_client *master;
static bool pumping;

int chopin_cp_adc(u8 part, u8 reg, u16 word);
int chopin_cp_master(struct i2c_client *client);
int chopin_cp_control(int mv, int vbat, bool dual, bool start, int max_ibat,
		       int *ibus, int *ibat, int *min_ibus, bool *reduce);
int chopin_battery_sample(int *mv, int *ma, int *soc, int *temp);
int chopin_hvdcp(bool allow);
int chopin_charge_bind(int (*suspend)(void *, bool), void *data,
		       struct delayed_work *policy);

static bool southchip(u8 part)
{
	return part == 0 || part == 0x51;
}

int chopin_cp_adc(u8 part, u8 reg, u16 word)
{
	int raw = word & 0x7fff;

	if (word & BIT(15))
		raw = -raw;
	if (reg == 0x26)
		return raw * 5; /* deci-C */
	if (!southchip(part))
		return raw;
	switch (reg) {
	case 0x16: return raw * 25 / 16; /* IBUS */
	case 0x18: return raw * 15 / 4;  /* VBUS */
	case 0x1a: return raw * 5;       /* VAC */
	case 0x1c: return raw * 5 / 4;   /* VOUT */
	case 0x1e: return DIV_ROUND_CLOSEST(raw * 503, 400); /* VBAT */
	case 0x20: return raw * 25 / 8;  /* IBAT */
	default: return raw;
	}
}
EXPORT_SYMBOL_GPL(chopin_cp_adc);

static int slave_read(struct chopin_gauge *fg, u8 reg, bool wide)
{
	u16 value;
	int ret = chopin_fifo_read(fg->dev, fg->base, BQ_SLAVE_ADDR, reg, wide, &value);

	return ret ?: (wide ? swab16(value) : value);
}

/* A non-NULL fg selects the clocked, locked FIFO slave. */
static int cp_read(struct chopin_gauge *fg, u8 reg)
{
	return fg ? slave_read(fg, reg, false) : i2c_smbus_read_byte_data(master, reg);
}

static int cp_write(struct chopin_gauge *fg, u8 reg, u8 mask, u8 bits)
{
	int old = cp_read(fg, reg), ret;
	u8 next;

	if (old < 0)
		return old;
	next = (old & ~mask) | bits;
	ret = fg ? chopin_fifo_write8(fg->dev, fg->base, BQ_SLAVE_ADDR, reg, next) :
		   i2c_smbus_write_byte_data(master, reg, next);
	if (ret)
		return ret;
	ret = cp_read(fg, reg);
	return ret < 0 ? ret : ((ret & mask) == bits ? 0 : -EIO);
}

static int cp_off(struct chopin_gauge *fg)
{
	int i, ret;

	for (i = 0; i < 3; i++) {
		ret = cp_read(fg, 0x0c);
		if (ret >= 0 && !(ret & BIT(7)))
			break;
		ret = cp_write(fg, 0x0c, BIT(7), 0);
		if (!ret)
			break;
	}
	if (ret < 0)
		return ret;
	/* Do not let an idle watchdog reset the continuous ADC. */
	ret = cp_read(fg, 0x0b);
	if (ret < 0)
		return ret;
	return (ret & BIT(2)) ? 0 : cp_write(fg, 0x0b, 0x84, BIT(2));
}

static int cp_configure(struct chopin_gauge *fg)
{
	/* chopin-mt6891.dtsi thresholds and ti_ares/bq25970_reg.h.
	 * Keep die monitoring on. External TS pins are unused on K10A.
	 */
	static const struct { u8 reg, mask, bits; } settings[] = {
		{ 0x31, 0x01, 0 }, /* DIV2 */
		{ 0x00, 0xbf, (4650 - 3500) / 25 },
		{ 0x01, 0xbf, (4625 - 3500) / 25 },
		{ 0x02, 0xff, (7000 - 2000) / 100 },
		{ 0x03, 0xff, (6000 - 2000) / 100 },
		{ 0x05, 0x07, 13 - 11 }, /* AC OVP */
		{ 0x06, 0xff, (12000 - 5950) / 50 },
		{ 0x07, 0xff, (11000 - 6000) / 50 },
		{ 0x08, 0x8f, (3750 - 1000) / 250 },
		{ 0x09, 0xff, 3500 / 50 },
		{ 0x2a, 0xff, (75 - 30) * 2 },
		{ 0x2b, 0xfc, 0x80 }, /* 100 ms soft start, 300 mA UCP */
		{ 0x0c, 0x87, 0x06 },
		{ 0x15, 0xff, 0 },
		{ 0x14, 0xff, 0x80 },
		{ 0x0b, 0x87, 2 }, /* watchdog enabled, 5 seconds */
	};
	int i, ret;

	ret = cp_read(fg, 0x0c);
	if (ret < 0 || (ret & 0xe0)) /* dual standalone, both disabled */
		return -EIO;
	for (i = 0; i < ARRAY_SIZE(settings); i++) {
		ret = cp_write(fg, settings[i].reg, settings[i].mask, settings[i].bits);
		if (ret)
			return ret;
	}
	return cp_write(fg, 0x35, BIT(6), fg ? BIT(6) : 0);
}

static int cp_check(struct chopin_gauge *fg, int mv, int vbat, bool start,
		    int *ibus, int *ibat, int *min_ibus, bool *reduce)
{
	static const u8 regs[] = { 0x16, 0x18, 0x1e, 0x20, 0x26 };
	enum { IBUS, VBUS, VBAT, IBAT, TDIE };
	int sample[ARRAY_SIZE(regs)], i, raw, ctrl, status, wd, alarm;
	int part = cp_read(fg, 0x13);

	if (part < 0 || !southchip(part))
		return -ENODEV;
	if (start && cp_configure(fg))
		return -EIO;
	ctrl = cp_read(fg, 0x0c);
	status = cp_read(fg, 0x0a);
	wd = cp_read(fg, 0x0b);
	alarm = cp_read(fg, 0x0d);
	if (ctrl < 0 || (ctrl & 0xe7) != (start ? 6 : 0x86) ||
	    status < 0 || (status & 0xfb) || (!start && !(status & BIT(2))) ||
	    wd < 0 || (wd & 0x8f) != 2 || alarm < 0 || (alarm & BIT(7)) ||
	    (start && (alarm & 0x70)) ||
	    cp_read(fg, 0x10) || cp_read(fg, 0x11) ||
	    cp_read(fg, 0x14) != 0x80 || cp_read(fg, 0x15) != 0)
		return -EIO;
	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		raw = fg ? slave_read(fg, regs[i], true) :
			   i2c_smbus_read_word_swapped(master, regs[i]);
		if (raw < 0)
			return raw;
		sample[i] = chopin_cp_adc(part, regs[i], raw);
	}
	if (sample[IBUS] < 0 || sample[IBUS] >= 3750 || abs(sample[VBUS] - mv) > 250 ||
	    sample[VBUS] < 2 * sample[VBAT] || sample[VBUS] > 2 * sample[VBAT] + 950 ||
	    sample[VBAT] < 3400 || sample[VBAT] >= 4460 || abs(sample[VBAT] - vbat) > 150 ||
	    sample[IBAT] < 0 || sample[IBAT] >= 7000 || sample[TDIE] <= 0 || sample[TDIE] > 850)
		return -ERANGE;
	/* A regulation alarm calls for a lower PPS voltage. A latched
	 * overcurrent/overvoltage fault above still shuts down both pumps.
	 */
	if ((alarm & 0x70) || sample[IBUS] >= 3500 || sample[IBAT] >= 6000)
		*reduce = true;
	*min_ibus = min(*min_ibus, sample[IBUS]);
	*ibus += sample[IBUS];
	*ibat += sample[IBAT];
	return 0;
}

static int cp_start(struct chopin_gauge *fg)
{
	int status, ret = cp_write(fg, 0x0c, BIT(7), BIT(7));

	if (ret)
		return ret;
	msleep(30);
	status = cp_read(fg, 0x0a);
	if (status != BIT(2) || cp_read(fg, 0x10) || cp_read(fg, 0x11))
		return -EIO;
	return 0;
}

static int pumps_off(void)
{
	int ret = 0, err;
	struct chopin_gauge *fg = gauge;

	lockdep_assert_held(&power_lock);
	/* mi,cp-master-disable-fisrt: disable physical 0x65 first. */
	err = master ? cp_off(NULL) : 0;
	if (fg && fg->bq_slave_present) {
		guard(mutex)(&fg->lock);
		ret = clk_prepare_enable(fg->clk);
		if (!ret) {
			ret = cp_off(fg);
			clk_disable_unprepare(fg->clk);
		}
	}
	if (!ret && !err)
		pumping = false;
	return ret ?: err;
}

int chopin_cp_master(struct i2c_client *client)
{
	int ret;

	guard(mutex)(&power_lock);
	if (client && master)
		return -EBUSY;
	if (client)
		master = client;
	ret = pumps_off();
	if (!client || ret)
		master = NULL;
	return ret;
}
EXPORT_SYMBOL_GPL(chopin_cp_master);

/* mv == 0 always attempts both disables, including after partial startup. */
int chopin_cp_control(int mv, int vbat, bool dual, bool start, int max_ibat,
		       int *ibus, int *ibat, int *min_ibus, bool *reduce)
{
	struct chopin_gauge *fg;
	int ret;
	int ibat_ceil = min(max_ibat, dual ? 12400 : 6000);

	guard(mutex)(&power_lock);
	fg = gauge;
	if (!mv)
		return pumps_off();
	if (!master || !fg || !fg->bq_slave_present || start == pumping) {
		pumps_off();
		return -ENODEV;
	}
	mutex_lock(&fg->lock);
	ret = clk_prepare_enable(fg->clk);
	if (!ret) {
		*ibus = *ibat = 0;
		*min_ibus = INT_MAX;
		*reduce = false;
		ret = cp_check(fg, mv, vbat, start, ibus, ibat, min_ibus, reduce);
		if (!ret && dual)
			ret = cp_check(NULL, mv, vbat, start, ibus, ibat, min_ibus, reduce);
		if (!ret && !dual) {
			int ctrl = cp_read(NULL, 0x0c);

			if (ctrl < 0 || (ctrl & BIT(7)))
				ret = -EIO;
		}
		if (!ret && (*ibat > ibat_ceil || (start && (*ibus > 100 || *ibat > 200))))
			ret = -ERANGE;
		if (!ret && start) {
			pumping = true;
			if (dual) {
				ret = cp_start(NULL);
				*ibus = *ibat = 0;
				if (!ret)
					ret = cp_check(NULL, mv, vbat, false, ibus, ibat,
						       min_ibus, reduce);
				if (!ret && (*reduce || *ibat > ibat_ceil))
					ret = -ERANGE;
			}
			if (!ret)
				ret = cp_start(fg);
			if (!ret) {
				*ibus = *ibat = 0;
				*min_ibus = INT_MAX;
				ret = cp_check(fg, mv, vbat, false, ibus, ibat, min_ibus, reduce);
				if (!ret && dual)
					ret = cp_check(NULL, mv, vbat, false, ibus, ibat,
						       min_ibus, reduce);
				if (!ret && (*reduce || *ibat > ibat_ceil))
					ret = -ERANGE;
			}
		} else if (!ret) {
			/* Force a watchdog write, even if the period is unchanged. */
			ret = cp_write(fg, 0x0b, 0x87, 2);
			if (!ret && dual)
				ret = cp_write(NULL, 0x0b, 0x87, 2);
		}
		clk_disable_unprepare(fg->clk);
	}
	mutex_unlock(&fg->lock);
	if (ret)
		pumps_off();
	return ret;
}
EXPORT_SYMBOL_GPL(chopin_cp_control);

static int xm_sample(struct chopin_gauge *fg)
{
	u16 type, vin;
	int ret;

	ret = chopin_fifo_read(fg->dev, fg->base, XM350_ADDR, 0x11, true, &type);
	if (!ret)
		ret = chopin_fifo_read(fg->dev, fg->base, XM350_ADDR, 0x12, true, &vin);
	/* Error code 4 is QC3+ detection success. */
	if (ret || ((type >> 8) && (type >> 8) != 4) || swab16(vin) > 1023) {
		fg->xm350_chgt = fg->xm350_vin = 0;
		return ret ?: -EIO;
	}
	fg->xm350_chgt = type & 0x1f;
	fg->xm350_vin = swab16(vin) * 2400 * 502 / (1024 * 62);
	return 0;
}

/* QC2 mode selection also works on QC3 adapters. Do not send DP/DM
 * commands on a PD link or infer 9 V from the charger type alone.
 */
int chopin_hvdcp(bool allow)
{
	struct chopin_gauge *fg;
	int ret, raw, part;

	guard(mutex)(&power_lock);
	fg = gauge;
	if (!fg || !fg->xm350_present)
		return 0;
	guard(mutex)(&fg->lock);
	if (!allow && !fg->hvdcp)
		return 0;
	ret = clk_prepare_enable(fg->clk);
	if (ret)
		return ret;
	if (!allow) {
		ret = chopin_fifo_write8(fg->dev, fg->base, XM350_ADDR, 0x05, 0);
		if (!ret)
			fg->hvdcp = false;
		goto out;
	}
	ret = xm_sample(fg);
	if (ret || !master)
		goto out;
	if (!fg->hvdcp) {
		if (fg->xm350_chgt == 0x10 ||
		    (fg->xm350_chgt >= 5 && fg->xm350_chgt <= 11)) {
			ret = chopin_fifo_write8(fg->dev, fg->base, XM350_ADDR, 0x05, 1);
			fg->hvdcp = !ret;
		}
		goto out;
	}
	if (fg->xm350_chgt < 6 || fg->xm350_chgt > 11)
		goto out;
	part = cp_read(NULL, 0x13);
	raw = i2c_smbus_read_word_swapped(master, 0x18);
	if (part < 0 || raw < 0 || !southchip(part) || cp_read(NULL, 0x10)) {
		ret = -EIO;
		goto out;
	}
	raw = chopin_cp_adc(part, 0x18, raw);
	if (abs(raw - fg->xm350_vin) > 500)
		ret = -ERANGE;
	else if (raw >= 8500 && raw <= 9500)
		ret = 9000;
	else if (raw >= 4500 && raw <= 5500 && !fg->qc_requested) {
		ret = chopin_fifo_write8(fg->dev, fg->base, XM350_ADDR, 0x02, 2);
		fg->qc_requested = !ret;
	} else if (raw < 4500 || raw > 9500)
		ret = -ERANGE;
out:
	if (!fg->hvdcp)
		fg->qc_requested = false;
	clk_disable_unprepare(fg->clk);
	return ret;
}
EXPORT_SYMBOL_GPL(chopin_hvdcp);

static void sample_i2c0_aux(struct chopin_gauge *fg)
{
	static const u8 regs[] = { 0x18, 0x16, 0x1e, 0x26 };
	int *values[] = { &fg->bq_slave_vbus_mv, &fg->bq_slave_ibus_ma,
			  &fg->bq_slave_vbat_mv, &fg->bq_slave_tdie_dc };
	int raw, i;

	if (fg->xm350_present)
		xm_sample(fg);
	if (!fg->bq_slave_present)
		return;
	fg->slave_valid = false;
	raw = slave_read(fg, 0x0c, false);
	if (raw < 0)
		return;
	fg->bq_slave_ctrl = raw;
	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		raw = slave_read(fg, regs[i], true);
		if (raw < 0)
			return;
		*values[i] = chopin_cp_adc(fg->bq_slave_part, regs[i], raw);
	}
	fg->slave_valid = true;
}

/* Never call into the PMU with either FIFO or pump locks held. */
static DEFINE_MUTEX(suspend_lock);
static int (*suspend_input)(void *, bool);
static void *suspend_data;
static struct delayed_work *charge_policy;
static struct power_supply *health_psy;
static bool suspended;

static ssize_t input_suspend_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(suspended));
}

static ssize_t input_suspend_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t len)
{
	bool stop;
	int ret;

	if (!sysfs_streq(buf, "0") && !sysfs_streq(buf, "1"))
		return -EINVAL;
	stop = buf[0] == '1';
	guard(mutex)(&suspend_lock);
	if (!suspend_input)
		return -ENODEV;
	ret = suspend_input(suspend_data, stop);
	/* A failed shutdown still latches the inhibit for the next retry. */
	if (!ret || stop)
		WRITE_ONCE(suspended, stop);
	if (ret)
		return ret;
	power_supply_changed(dev_get_drvdata(dev));
	return len;
}
static DEVICE_ATTR(input_suspend, 0660, input_suspend_show, input_suspend_store);

int chopin_charge_bind(int (*suspend)(void *, bool), void *data,
		       struct delayed_work *policy)
{
	struct power_supply *psy = NULL;
	int ret = 0;

	mutex_lock(&suspend_lock);
	if (!suspend) {
		/* Drain active stores outside the lock they take. */
		suspend_input = NULL;
		charge_policy = NULL;
		suspend_data = NULL;
		psy = health_psy;
		if (psy)
			get_device(&psy->dev);
	} else if (suspend_input) {
		ret = -EBUSY;
	} else {
		if (suspended)
			ret = suspend(data, true);
		if (!ret && health_psy)
			ret = device_create_file(&health_psy->dev, &dev_attr_input_suspend);
		if (!ret) {
			suspend_input = suspend;
			suspend_data = data;
			charge_policy = policy;
		}
	}
	mutex_unlock(&suspend_lock);
	if (psy) {
		device_remove_file(&psy->dev, &dev_attr_input_suspend);
		put_device(&psy->dev);
	}
	return ret;
}
EXPORT_SYMBOL_GPL(chopin_charge_bind);

int chopin_battery_sample(int *mv, int *ma, int *soc, int *temp)
{
	struct chopin_gauge *fg;
	u16 v, a, s, t;
	int ret;

	guard(mutex)(&power_lock);
	fg = gauge;
	if (!fg)
		return -ENODEV;
	guard(mutex)(&fg->lock);
	ret = clk_prepare_enable(fg->clk);
	if (ret)
		return ret;
	ret = read_measurement(fg, FG_VOLT, &v);
	if (!ret)
		ret = read_measurement(fg, FG_CURRENT, &a);
	if (!ret)
		ret = read_measurement(fg, FG_SOC, &s);
	if (!ret)
		ret = read_measurement(fg, FG_TEMP, &t);
	clk_disable_unprepare(fg->clk);
	if (ret || v < 1500 || v > 5500 || s > 100 || t < 2000 || t > 4000)
		return ret ?: -ERANGE;
	*mv = v;
	*ma = (s16)a;
	*soc = s;
	*temp = t - 2730;
	return 0;
}
EXPORT_SYMBOL_GPL(chopin_battery_sample);

static int sample_gauge(struct chopin_gauge *fg)
{
	u16 sample[FG_COUNT];
	int i, ret;

	ret = clk_prepare_enable(fg->clk);
	if (ret)
		return ret;
	for (i = 0; i < FG_COUNT; i++) {
		ret = read_measurement(fg, i, &sample[i]);
		if (ret)
			break;
		usleep_range(120, 250);
	}
	if (!ret)
		sample_i2c0_aux(fg);
	clk_disable_unprepare(fg->clk);
	if (ret)
		return ret;
	if (sample[FG_TEMP] < 2000 || sample[FG_TEMP] > 4000 ||
	    sample[FG_VOLT] < 1500 || sample[FG_VOLT] > 5500 ||
	    sample[FG_SOC] > 100 || !sample[FG_CAPACITY] ||
	    sample[FG_CAPACITY] > 8000 || sample[FG_LEFT] > 8000 ||
	    sample[FG_STATUS] == 0xffff) {
		dev_warn_ratelimited(fg->dev, "invalid battery sample T=%u V=%u SOC=%u FCC=%u\n",
				     sample[FG_TEMP], sample[FG_VOLT], sample[FG_SOC],
				     sample[FG_CAPACITY]);
		return -ERANGE;
	}
	memcpy(fg->words, sample, sizeof(sample));
	return 0;
}

static int fg_derive_health(const u16 *w)
{
	int temp_deci = (int)w[FG_TEMP] - 2730;

	if (temp_deci >= 600)
		return POWER_SUPPLY_HEALTH_OVERHEAT;
	if (temp_deci <= 0)
		return POWER_SUPPLY_HEALTH_COLD;
	if (w[FG_VOLT] >= 4600)
		return POWER_SUPPLY_HEALTH_OVERVOLTAGE;
	return POWER_SUPPLY_HEALTH_GOOD;
}

static int fg_derive_status(const u16 *w)
{
	if (w[FG_STATUS] & FG_FULL)
		return POWER_SUPPLY_STATUS_FULL;
	if ((s16)w[FG_CURRENT] < 0)
		return POWER_SUPPLY_STATUS_DISCHARGING;
	if ((s16)w[FG_CURRENT] > 0)
		return POWER_SUPPLY_STATUS_CHARGING;
	return POWER_SUPPLY_STATUS_NOT_CHARGING;
}

static bool fg_should_notify(struct chopin_gauge *fg, bool valid)
{
	int cur_mv, prev_mv, cur_t, prev_t;

	if (valid != fg->valid || !fg->has_notified)
		return true;
	if (!valid)
		return false;
	if (fg->words[FG_SOC] != fg->last_notified[FG_SOC] ||
	    fg->words[FG_STATUS] != fg->last_notified[FG_STATUS] ||
	    fg->words[FG_CYCLES] != fg->last_notified[FG_CYCLES] ||
	    fg_derive_status(fg->words) != fg_derive_status(fg->last_notified) ||
	    fg_derive_health(fg->words) != fg_derive_health(fg->last_notified))
		return true;
	cur_t = ((int)fg->words[FG_TEMP] - 2730) / 10;
	prev_t = ((int)fg->last_notified[FG_TEMP] - 2730) / 10;
	if (cur_t != prev_t)
		return true;
	cur_mv = fg->words[FG_VOLT];
	prev_mv = fg->last_notified[FG_VOLT];
	if (abs(cur_mv - prev_mv) >= 25)
		return true;
	if (time_after_eq(jiffies, fg->last_notify_jiffies + 60 * HZ))
		return true;
	return false;
}

static void refresh_gauge(struct work_struct *work)
{
	struct chopin_gauge *fg = container_of(to_delayed_work(work),
					       struct chopin_gauge, refresh);
	bool notify, valid;

	mutex_lock(&fg->lock);
	valid = !sample_gauge(fg);
	notify = fg_should_notify(fg, valid);
	fg->valid = valid;
	if (notify) {
		memcpy(fg->last_notified, fg->words, sizeof(fg->last_notified));
		fg->last_notify_jiffies = jiffies;
		fg->has_notified = true;
	}
	mutex_unlock(&fg->lock);
	if (notify) {
		power_supply_changed(fg->psy);
		if (fg->bms_psy)
			power_supply_changed(fg->bms_psy);
	}
	queue_delayed_work(system_freezable_wq, &fg->refresh, 10 * HZ);
}

static enum power_supply_property fg_properties[] = {
	POWER_SUPPLY_PROP_PRESENT, POWER_SUPPLY_PROP_STATUS, POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_TECHNOLOGY, POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_CAPACITY_LEVEL,
	POWER_SUPPLY_PROP_VOLTAGE_NOW, POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_CURRENT_NOW, POWER_SUPPLY_PROP_CURRENT_AVG,
	POWER_SUPPLY_PROP_TEMP, POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_CHARGE_FULL, POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
};

static int gauge_get(struct power_supply *psy, enum power_supply_property prop,
		     union power_supply_propval *val)
{
	struct chopin_gauge *fg = power_supply_get_drvdata(psy);
	u16 w[FG_COUNT];
	int temp_deci;

	mutex_lock(&fg->lock);
	if (!fg->valid) {
		mutex_unlock(&fg->lock);
		return -ENODATA;
	}
	memcpy(w, fg->words, sizeof(w));
	mutex_unlock(&fg->lock);

	temp_deci = (int)w[FG_TEMP] - 2730;

	switch (prop) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		break;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LIPO;
		break;
	case POWER_SUPPLY_PROP_HEALTH:
		if (temp_deci >= 600)
			val->intval = POWER_SUPPLY_HEALTH_OVERHEAT;
		else if (temp_deci <= 0)
			val->intval = POWER_SUPPLY_HEALTH_COLD;
		else if (w[FG_VOLT] >= 4600)
			val->intval = POWER_SUPPLY_HEALTH_OVERVOLTAGE;
		else
			val->intval = POWER_SUPPLY_HEALTH_GOOD;
		break;
	case POWER_SUPPLY_PROP_CAPACITY_LEVEL:
		if (w[FG_STATUS] & FG_FULL || w[FG_SOC] >= 100)
			val->intval = POWER_SUPPLY_CAPACITY_LEVEL_FULL;
		else if (w[FG_SOC] >= 80)
			val->intval = POWER_SUPPLY_CAPACITY_LEVEL_HIGH;
		else if (w[FG_SOC] >= 20)
			val->intval = POWER_SUPPLY_CAPACITY_LEVEL_NORMAL;
		else if (w[FG_SOC] >= 5)
			val->intval = POWER_SUPPLY_CAPACITY_LEVEL_LOW;
		else
			val->intval = POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:
		val->intval = 4450000;
		break;
	case POWER_SUPPLY_PROP_STATUS:
		if (w[FG_STATUS] & FG_FULL)
			val->intval = POWER_SUPPLY_STATUS_FULL;
		else if ((s16)w[FG_CURRENT] < 0)
			val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
		else if ((s16)w[FG_CURRENT] > 0)
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
		else
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		break;
	case POWER_SUPPLY_PROP_TEMP:
		val->intval = temp_deci;
		break;
	case POWER_SUPPLY_PROP_CAPACITY:
		val->intval = w[FG_SOC];
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = w[FG_VOLT] * 1000;
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		val->intval = (s16)w[FG_CURRENT] * 1000;
		break;
	case POWER_SUPPLY_PROP_CURRENT_AVG:
		val->intval = (s16)w[FG_AVERAGE] * 1000;
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		val->intval = fg->design_uah;
		break;
	case POWER_SUPPLY_PROP_CHARGE_COUNTER:
		val->intval = w[FG_LEFT] * 1000;
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL:
		val->intval = w[FG_CAPACITY] * 1000;
		break;
	case POWER_SUPPLY_PROP_CYCLE_COUNT:
		val->intval = w[FG_CYCLES];
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static const struct power_supply_desc gauge_desc = {
	.name = "battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = fg_properties,
	.num_properties = ARRAY_SIZE(fg_properties),
	.get_property = gauge_get,
};

static const struct power_supply_desc bms_desc = {
	.name = "bms",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = fg_properties,
	.num_properties = ARRAY_SIZE(fg_properties),
	.get_property = gauge_get,
};

static enum power_supply_property xm350_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_STATUS,
};

static int xm350_get(struct power_supply *psy, enum power_supply_property prop,
		     union power_supply_propval *val)
{
	struct chopin_gauge *fg = power_supply_get_drvdata(psy);

	guard(mutex)(&fg->lock);
	switch (prop) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = fg->xm350_present ? 1 : 0;
		return 0;
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = (fg->xm350_vin > 3000) ? 1 : 0;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = fg->xm350_vin * 1000;
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		val->intval = fg->xm350_vin > 3000 ? POWER_SUPPLY_STATUS_CHARGING :
						      POWER_SUPPLY_STATUS_UNKNOWN;
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct power_supply_desc xm350_desc = {
	.name = "Charger_Identify",
	.type = POWER_SUPPLY_TYPE_UNKNOWN,
	.properties = xm350_props,
	.num_properties = ARRAY_SIZE(xm350_props),
	.get_property = xm350_get,
};

static enum power_supply_property bq_slave_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
	POWER_SUPPLY_PROP_TEMP,
};

static int bq_slave_get(struct power_supply *psy, enum power_supply_property prop,
			union power_supply_propval *val)
{
	struct chopin_gauge *fg = power_supply_get_drvdata(psy);

	guard(mutex)(&fg->lock);
	if (!fg->slave_valid && prop != POWER_SUPPLY_PROP_PRESENT)
		return -ENODATA;
	switch (prop) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = fg->bq_slave_present ? 1 : 0;
		return 0;
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = !!(fg->bq_slave_ctrl & BIT(7));
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		val->intval = (fg->bq_slave_ctrl & BIT(7)) ? POWER_SUPPLY_STATUS_CHARGING :
							     POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = fg->bq_slave_vbus_mv * 1000;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		val->intval = fg->bq_slave_ibus_ma * 1000;
		return 0;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		val->intval = fg->bq_slave_vbat_mv * 1000;
		return 0;
	case POWER_SUPPLY_PROP_TEMP:
		val->intval = fg->bq_slave_tdie_dc;
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct power_supply_desc bq_slave_desc = {
	.name = "bq2597x-slave",
	.type = POWER_SUPPLY_TYPE_MAINS,
	.properties = bq_slave_props,
	.num_properties = ARRAY_SIZE(bq_slave_props),
	.get_property = bq_slave_get,
};

static void gauge_stop(void *data)
{
	struct chopin_gauge *fg = data;

	cancel_delayed_work_sync(&fg->refresh);
	mutex_lock(&suspend_lock);
	health_psy = NULL;
	mutex_unlock(&suspend_lock);
	device_remove_file(&fg->psy->dev, &dev_attr_input_suspend);
	mutex_lock(&power_lock);
	pumps_off();
	gauge = NULL;
	mutex_unlock(&power_lock);
}

static atomic_t chopin_chg_limit = ATOMIC_INIT(0);
static int chopin_bl_level;
extern int chopin_thermal_scene(void);

int chopin_pump_ibus_threshold(void);
int chopin_pump_ibus_threshold(void)
{
	int (*read_scene)(void) = symbol_get(chopin_thermal_scene);
	int scene = 0;

	if (read_scene) {
		scene = read_scene();
		symbol_put(chopin_thermal_scene);
	}
	/* mtk_charger_intf_mi.h: GAME and GAME_HIGHLOAD. */
	return scene == 2 || (scene == 1 && READ_ONCE(chopin_bl_level) > 1900) ?
		3350 : 2500;
}
EXPORT_SYMBOL_GPL(chopin_pump_ibus_threshold);

int chopin_battery_charge_limit(void);
int chopin_battery_charge_limit(void)
{
	return atomic_read(&chopin_chg_limit);
}
EXPORT_SYMBOL_GPL(chopin_battery_charge_limit);

/* 4.14 power_supply_core registered a thermal cooling device for the
 * battery. GKI 6.18 no longer does this. mi_thermald writes cur_state,
 * while the battery sysfs attributes expose the same vote read-only.
 */
#define CHOPIN_COOLING_MAX 16

static int charge_get_max_state(struct thermal_cooling_device *cdev, unsigned long *state)
{
	*state = CHOPIN_COOLING_MAX;
	return 0;
}

static int charge_get_cur_state(struct thermal_cooling_device *cdev, unsigned long *state)
{
	*state = chopin_battery_charge_limit();
	return 0;
}

static int charge_set_cur_state(struct thermal_cooling_device *cdev, unsigned long state)
{
	if (state > CHOPIN_COOLING_MAX)
		return -EINVAL;
	/* Unbind drops this pointer before cancelling the policy worker. */
	guard(mutex)(&suspend_lock);
	if (atomic_xchg(&chopin_chg_limit, state) != state && charge_policy)
		mod_delayed_work(system_freezable_wq, charge_policy, 0);
	return 0;
}

static const struct thermal_cooling_device_ops charge_cooling_ops = {
	.get_max_state = charge_get_max_state,
	.get_cur_state = charge_get_cur_state,
	.set_cur_state = charge_set_cur_state,
};

static ssize_t charge_control_limit_show(struct device *dev,
					struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", chopin_battery_charge_limit());
}
static DEVICE_ATTR_RO(charge_control_limit);

static ssize_t charge_control_limit_max_show(struct device *dev,
					     struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", CHOPIN_COOLING_MAX);
}
static DEVICE_ATTR_RO(charge_control_limit_max);

static ssize_t charge_done_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct chopin_gauge *fg = power_supply_get_drvdata(dev_get_drvdata(dev));
	bool done, valid;

	mutex_lock(&fg->lock);
	valid = fg->valid;
	done = valid && !!(fg->words[FG_STATUS] & FG_FULL);
	mutex_unlock(&fg->lock);
	if (!valid)
		return -ENODATA;
	return sysfs_emit(buf, "%d\n", done ? 1 : 0);
}
static DEVICE_ATTR_RO(charge_done);

static struct attribute *batt_extra_attrs[] = {
	&dev_attr_charge_control_limit.attr,
	&dev_attr_charge_control_limit_max.attr,
	&dev_attr_charge_done.attr,
	NULL,
};
ATTRIBUTE_GROUPS(batt_extra);

static ssize_t soh_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_gauge *fg = power_supply_get_drvdata(dev_get_drvdata(dev));
	u32 full_uah = 0, design_uah = fg->design_uah ?: 5000000;
	bool valid;

	mutex_lock(&fg->lock);
	valid = fg->valid;
	if (valid)
		full_uah = (u32)fg->words[FG_CAPACITY] * 1000U;
	mutex_unlock(&fg->lock);
	if (!valid)
		return -ENODATA;
	return sysfs_emit(buf, "%u\n",
			  clamp_t(u32, full_uah ? (full_uah * 100U) / design_uah : 100U, 1U, 100U));
}
static DEVICE_ATTR_RO(soh);

static ssize_t soc_decimal_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_gauge *fg = power_supply_get_drvdata(dev_get_drvdata(dev));
	u32 left = 0, cap = 0, dec = 0;
	bool valid;

	mutex_lock(&fg->lock);
	valid = fg->valid;
	if (valid) {
		left = fg->words[FG_LEFT];
		cap = fg->words[FG_CAPACITY];
	}
	mutex_unlock(&fg->lock);
	if (!valid)
		return -ENODATA;
	if (cap)
		dec = (u32)(((u64)left * 10000ULL / cap) % 100ULL);
	return sysfs_emit(buf, "%u\n", dec);
}
static DEVICE_ATTR_RO(soc_decimal);

static ssize_t soc_decimal_rate_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "60\n");
}
static DEVICE_ATTR_RO(soc_decimal_rate);

static ssize_t fastcharge_mode_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_gauge *fg = power_supply_get_drvdata(dev_get_drvdata(dev));
	bool valid, fast;

	mutex_lock(&fg->lock);
	valid = fg->valid;
	fast = valid && ((s16)fg->words[FG_CURRENT] > 2500);
	mutex_unlock(&fg->lock);
	if (!valid)
		return -ENODATA;
	return sysfs_emit(buf, "%d\n", fast ? 1 : 0);
}
static DEVICE_ATTR_RO(fastcharge_mode);

/* The vendor verifier supplies a fresh challenge. Only the gauge computes
 * the response. Use the same byte transactions as battery_ares/bq27z561_fg.
 * No general register access is exposed to userspace.
 */
static int gauge_challenge(struct chopin_gauge *fg, const u8 *challenge)
{
	u8 sum = 0;
	int i, ret;
	u16 val;

	lockdep_assert_held(&fg->lock);
	ret = clk_prepare_enable(fg->clk);
	if (ret)
		return ret;
	for (i = 0; i < 2; i++) {
		ret = chopin_fifo_write8(fg->dev, fg->base, FG_ADDR, 0x3e + i, 0);
		if (ret)
			goto out;
	}
	msleep(2);
	for (i = 0; i < sizeof(fg->digest); i++) {
		sum += challenge[i];
		ret = chopin_fifo_write8(fg->dev, fg->base, FG_ADDR, 0x40 + i, challenge[i]);
		if (ret)
			goto out;
	}
	ret = chopin_fifo_write8(fg->dev, fg->base, FG_ADDR, 0x60, 0xff - sum);
	if (!ret)
		ret = chopin_fifo_write8(fg->dev, fg->base, FG_ADDR, 0x61, 0x24);
	if (ret)
		goto out;
	msleep(300);
	for (i = 0; i < sizeof(fg->digest); i++) {
		ret = chopin_fifo_read(fg->dev, fg->base, FG_ADDR, 0x40 + i, false, &val);
		if (ret)
			goto out;
		fg->digest[i] = val;
	}
	if (!memcmp(challenge, fg->digest, sizeof(fg->digest)))
		ret = -EIO;
out:
	clk_disable_unprepare(fg->clk);
	return ret;
}

static ssize_t verify_digest_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct chopin_gauge *fg = dev_get_drvdata(dev);
	u8 challenge[sizeof(fg->digest)];
	size_t len = count;
	int ret;

	guard(mutex)(&fg->lock);
	fg->digest_valid = false;
	fg->digest_read = false;
	fg->authenticated = false;
	memzero_explicit(fg->digest, sizeof(fg->digest));
	if (len && (buf[len - 1] == '\n' || !buf[len - 1]))
		len--;
	if (len != sizeof(challenge) * 2 || hex2bin(challenge, buf, sizeof(challenge)))
		return -EINVAL;
	ret = gauge_challenge(fg, challenge);
	memzero_explicit(challenge, sizeof(challenge));
	if (ret) {
		memzero_explicit(fg->digest, sizeof(fg->digest));
		return ret;
	}
	fg->digest_valid = true;
	return count;
}

static ssize_t verify_digest_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_gauge *fg = dev_get_drvdata(dev);

	guard(mutex)(&fg->lock);
	if (!fg->digest_valid)
		return -ENODATA;
	fg->digest_read = true;
	return sysfs_emit(buf, "%*phN", (int)sizeof(fg->digest), fg->digest);
}
static DEVICE_ATTR(verify_digest, 0660, verify_digest_show, verify_digest_store);

static ssize_t authentic_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_gauge *fg = power_supply_get_drvdata(dev_get_drvdata(dev));

	guard(mutex)(&fg->lock);
	return sysfs_emit(buf, "%d\n", fg->authenticated);
}

static ssize_t authentic_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct chopin_gauge *fg = power_supply_get_drvdata(dev_get_drvdata(dev));
	int val;

	if (kstrtoint(buf, 10, &val) || (val != 0 && val != 1))
		return -EINVAL;
	mutex_lock(&fg->lock);
	if (val && !fg->digest_read) {
		mutex_unlock(&fg->lock);
		return -ESTALE;
	}
	fg->authenticated = val;
	fg->digest_read = false;
	fg->digest_valid = false;
	memzero_explicit(fg->digest, sizeof(fg->digest));
	mutex_unlock(&fg->lock);
	power_supply_changed(dev_get_drvdata(dev));
	return count;
}
static DEVICE_ATTR_RW(authentic);

bool chopin_battery_authenticated(void);
bool chopin_battery_authenticated(void)
{
	guard(mutex)(&power_lock);
	if (!gauge)
		return false;
	guard(mutex)(&gauge->lock);
	return gauge->authenticated;
}
EXPORT_SYMBOL_GPL(chopin_battery_authenticated);

/* Reproduce the stock sysfs path used by batterysecret and vendor genfscon
 * while the single FIFO driver retains exclusive ownership of I2C0.
 */
static void gauge_unregister_node(void *node)
{
	platform_device_unregister(node);
}

static struct device *gauge_register_path(struct chopin_gauge *fg)
{
	static const char * const names[] = { "11015000.i2c0", "i2c-0", "0-0055" };
	struct device *parent = NULL;
	struct platform_device *node;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(names); i++) {
		node = platform_device_register_data(parent, names[i], PLATFORM_DEVID_NONE,
						     NULL, 0);
		if (IS_ERR(node))
			return ERR_CAST(node);
		ret = devm_add_action_or_reset(fg->dev, gauge_unregister_node, node);
		if (ret)
			return ERR_PTR(ret);
		parent = &node->dev;
	}
	dev_set_drvdata(parent, fg);
	ret = device_create_file(parent, &dev_attr_verify_digest);
	return ret ? ERR_PTR(ret) : parent;
}

static void gauge_unregister_bms(void *psy)
{
	power_supply_unregister(psy);
}

static struct attribute *bms_extra_attrs[] = {
	&dev_attr_soh.attr,
	&dev_attr_soc_decimal.attr,
	&dev_attr_soc_decimal_rate.attr,
	&dev_attr_fastcharge_mode.attr,
	&dev_attr_authentic.attr,
	NULL,
};
ATTRIBUTE_GROUPS(bms_extra);

static int gauge_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct power_supply_config cfg = {};
	struct chopin_gauge *fg;
	struct device_node *node, *bus;
	struct device *bms_parent;
	struct thermal_cooling_device *cooler;
	struct resource res;
	u32 addr;
	int ret;

	fg = devm_kzalloc(dev, sizeof(*fg), GFP_KERNEL);
	if (!fg)
		return -ENOMEM;
	fg->dev = dev;
	mutex_init(&fg->lock);
	fg->clk = devm_clk_get(dev, "main");
	if (IS_ERR(fg->clk))
		return dev_err_probe(dev, PTR_ERR(fg->clk), "I2C0 clock\n");
	/* Use the board's battery device as the power-supply parent so the
	 * existing Android battery policy covers the standard class files.
	 * The exclusive bus is reserved from the generic I2C platform driver.
	 */
	bus = of_parse_phandle(dev->of_node, "xiaomi,gauge-bus", 0);
	if (!bus)
		return -ENODEV;
	ret = of_address_to_resource(bus, 0, &res);
	if (ret || of_device_is_available(bus) ||
	    !of_device_is_compatible(bus, "mediatek,i2c") ||
	    res.start != 0x11015000 || resource_size(&res) != 0x1000) {
		of_node_put(bus);
		return -ENODEV;
	}
	node = of_get_compatible_child(bus, "ti,bq27z561");
	of_node_put(bus);
	if (!node)
		return -ENODEV;
	ret = of_property_read_u32(node, "reg", &addr);
	if (!ret)
		ret = of_property_read_u32(node, "bq,charge-full-design", &fg->design_uah);
	of_node_put(node);
	if (ret || addr != FG_ADDR || fg->design_uah != 5000000)
		return -EINVAL;
	fg->base = devm_ioremap_resource(dev, &res);
	if (IS_ERR(fg->base))
		return PTR_ERR(fg->base);
	ret = sample_gauge(fg);
	if (ret)
		return dev_err_probe(dev, ret, "no valid BQ27Z561 sample\n");
	fg->valid = true;
	/* Probe companion I2C0 chips (XMUSB350 @ 0x35 and BQ2597x-slave @ 0x66). */
	if (!clk_prepare_enable(fg->clk)) {
		u16 val = 0;

		if (!chopin_fifo_read(dev, fg->base, XM350_ADDR, 0x14, false, &val)) {
			fg->xm350_present = true;
			fg->xm350_ver = val & 0xff;
		}
		if (!chopin_fifo_read(dev, fg->base, BQ_SLAVE_ADDR, 0x13, false, &val)) {
			fg->bq_slave_present = true;
			fg->bq_slave_part = val & 0xff;
			ret = cp_off(fg);
			if (!ret)
				ret = cp_write(fg, 0x15, 0xff, 0);
			if (!ret)
				ret = cp_write(fg, 0x14, 0xff, 0x80);
			if (ret) {
				clk_disable_unprepare(fg->clk);
				return dev_err_probe(dev, ret, "slave initialization failed\n");
			}
		}
		sample_i2c0_aux(fg);
		clk_disable_unprepare(fg->clk);
	}
	cfg.drv_data = fg;
	cfg.attr_grp = batt_extra_groups;
	fg->psy = devm_power_supply_register(dev, &gauge_desc, &cfg);
	if (IS_ERR(fg->psy))
		return PTR_ERR(fg->psy);
	cooler = devm_thermal_of_cooling_device_register(dev, NULL, gauge_desc.name,
						       fg, &charge_cooling_ops);
	if (IS_ERR(cooler))
		return dev_err_probe(dev, PTR_ERR(cooler), "battery cooling device\n");
	cfg.attr_grp = bms_extra_groups;
	bms_parent = gauge_register_path(fg);
	if (IS_ERR(bms_parent))
		return PTR_ERR(bms_parent);
	fg->bms_psy = power_supply_register(bms_parent, &bms_desc, &cfg);
	if (IS_ERR(fg->bms_psy))
		return PTR_ERR(fg->bms_psy);
	ret = devm_add_action_or_reset(dev, gauge_unregister_bms, fg->bms_psy);
	if (ret)
		return ret;
	cfg.attr_grp = NULL;
	if (fg->xm350_present) {
		fg->xm350_psy = devm_power_supply_register(dev, &xm350_desc, &cfg);
		if (IS_ERR(fg->xm350_psy))
			fg->xm350_psy = NULL;
	}
	if (fg->bq_slave_present) {
		fg->bq_slave_psy = devm_power_supply_register(dev, &bq_slave_desc, &cfg);
		if (IS_ERR(fg->bq_slave_psy))
			fg->bq_slave_psy = NULL;
	}
	INIT_DELAYED_WORK(&fg->refresh, refresh_gauge);
	ret = devm_add_action_or_reset(dev, gauge_stop, fg);
	if (ret)
		return ret;
	mutex_lock(&power_lock);
	gauge = fg;
	mutex_unlock(&power_lock);
	mutex_lock(&suspend_lock);
	health_psy = fg->psy;
	if (suspend_input)
		ret = device_create_file(&fg->psy->dev, &dev_attr_input_suspend);
	mutex_unlock(&suspend_lock);
	if (ret)
		return ret;
	queue_delayed_work(system_freezable_wq, &fg->refresh, 3 * HZ);
	dev_info(dev, "chopin I2C0 power stack active (bq27z561, xmusb350=%u ver=0x%02x, bq2597x-slave=%u part=0x%02x)\n",
		 fg->xm350_present, fg->xm350_ver, fg->bq_slave_present, fg->bq_slave_part);
	return 0;
}

static const struct of_device_id gauge_match[] = {
	{ .compatible = "xiaomi,chopin-gauge-pio" },
	{}
};

static struct platform_driver gauge_driver = {
	.probe = gauge_probe,
	.driver = {
		.name = "chopin-gauge",
		.suppress_bind_attrs = true,
		.of_match_table = gauge_match,
	},
};
#ifndef MODULE
builtin_platform_driver(gauge_driver);
#endif

struct chopin_light {
	struct led_classdev led;
	struct device *dev;
	struct clk *clk;
	void __iomem *base;
	struct mutex lock;
	u16 applied;
	u16 hw_level;
	bool bl_enabled;
};

#if IS_ENABLED(CONFIG_SND_SOC_CS35L41_I2C)
/*
 * Both Cirrus amplifiers and the panel controller are on I2C6. One driver
 * owns the FIFO. Do not register a second platform master over the same
 * registers. The codec adapter deliberately has no access to the panel,
 * battery gauge or any other I2C address.
 */
static int chopin_amp_fifo_prepare(void __iomem *b)
{
	u16 st;

	if (readw_poll_timeout_atomic(b + START, st, !(st & 1), 2, 1000)) {
		writew(1, b + SOFTRESET);
		udelay(5);
	}

	/* Fast-mode 390 kHz for CS35L41 DSP firmware/register I2C6 transfers. */
	writew(0, b + INTR_MASK);
	writew(0x0404, b + CLOCK_DIV);
	writew(0x001f, b + TIMING);
	writew(0x001f, b + LTIMING);
	writew(0, b + HIGH_SPEED);
	writew(3, b + IO_CONFIG);
	writew(0x1800, b + EXT_CONF);
	writew(2, b + DELAY_LEN);
	return 0;
}

static int chopin_amp_xfer(struct i2c_adapter *adapter, struct i2c_msg *msgs, int n)
{
	struct chopin_light *l = i2c_get_adapdata(adapter);
	void __iomem *b = l->base;
	u16 status;
	int i, ret;
	bool is_lm36273;

	if (n < 1 || n > 2 || !msgs[0].buf || (msgs[0].flags & ~I2C_M_DMA_SAFE))
		return -EOPNOTSUPP;
	is_lm36273 = (msgs[0].addr == 0x11);
	if (is_lm36273) {
		if (n == 1 && (msgs[0].len < 1 || msgs[0].len > 2))
			return -EOPNOTSUPP;
		if (n == 2 && (msgs[0].len != 1 || msgs[1].addr != 0x11 || !msgs[1].buf ||
			       (msgs[1].flags & ~I2C_M_DMA_SAFE) != I2C_M_RD || msgs[1].len != 1))
			return -EOPNOTSUPP;
	} else {
		if ((msgs[0].addr != 0x40 && msgs[0].addr != 0x42) ||
		    msgs[0].len != (n == 1 ? 8 : 4))
			return -EOPNOTSUPP;
		if (n == 2 && (msgs[1].addr != msgs[0].addr || !msgs[1].buf ||
			       (msgs[1].flags & ~I2C_M_DMA_SAFE) != I2C_M_RD || msgs[1].len != 4))
			return -EOPNOTSUPP;
	}

	guard(mutex)(&l->lock);
	ret = clk_prepare_enable(l->clk);
	if (ret)
		return ret;
	ret = chopin_amp_fifo_prepare(b);
	if (ret)
		goto done;
	writew(n == 2 ? CTRL_WRRD : BIT(5) | BIT(3), b + CONTROL);
	writew(msgs[0].addr << 1, b + SLAVE_ADDR);
	writew(0x1ff, b + INTR_STAT);
	writew(1, b + FIFO_CLR);
	writew(msgs[0].len, b + TX_LEN);
	writew(n == 2 ? msgs[1].len : 0, b + RX_LEN);
	writew(n, b + TRANS_LEN);
	for (i = 0; i < msgs[0].len; i++)
		writeb(msgs[0].buf[i], b + DATA_PORT);
	writew(1, b + START);
	ret = readw_poll_timeout_atomic(b + INTR_STAT, status,
					status & (XFER_ERR | COMPLETE), 2, 250);
	if (ret)
		ret = readw_poll_timeout(b + INTR_STAT, status,
					 status & (XFER_ERR | COMPLETE), 20, 30000);
	if (ret || (status & XFER_ERR)) {
		writew(1, b + SOFTRESET);
		ret = ret ?: -EREMOTEIO;
		goto done;
	}
	if (n == 2)
		for (i = 0; i < msgs[1].len; i++)
			msgs[1].buf[i] = readb(b + DATA_PORT);
	writew(status, b + INTR_STAT);
	ret = n;
done:
	clk_disable_unprepare(l->clk);
	return ret;
}

static u32 chopin_amp_caps(struct i2c_adapter *adapter)
{
	return I2C_FUNC_I2C;
}

static const struct i2c_algorithm chopin_amp_algo = {
	.xfer = chopin_amp_xfer,
	.functionality = chopin_amp_caps,
};

static const struct i2c_adapter_quirks chopin_amp_limits = {
	.flags = I2C_AQ_COMB_WRITE_THEN_READ,
	.max_num_msgs = 2,
	.max_read_len = 4,
	.max_write_len = 8,
	.max_comb_1st_msg_len = 4,
	.max_comb_2nd_msg_len = 4,
};

static void chopin_put_amp_node(void *node)
{
	of_node_put(node);
}

static int chopin_add_amp_bus(struct chopin_light *l)
{
	struct device_node *node = of_get_child_by_name(l->dev->of_node, "speaker-bus");
	struct i2c_adapter *adapter;
	int ret;

	if (!node)
		return 0;
	ret = devm_add_action_or_reset(l->dev, chopin_put_amp_node, node);
	if (ret)
		return ret;
	adapter = devm_kzalloc(l->dev, sizeof(*adapter), GFP_KERNEL);
	if (!adapter)
		return -ENOMEM;
	adapter->owner = THIS_MODULE;
	adapter->algo = &chopin_amp_algo;
	adapter->quirks = &chopin_amp_limits;
	adapter->dev.parent = l->dev;
	adapter->dev.of_node = node;
	strscpy(adapter->name, "chopin-i2c6-speakers", sizeof(adapter->name));
	i2c_set_adapdata(adapter, l);
	return devm_i2c_add_adapter(l->dev, adapter);
}
#endif

/* Keep display writes separate from I2C0. Only the I2C6 probe can call
 * this helper. Allow brightness LSB/MSB (0x04/0x05), BL_ENABLE (0x08),
 * and BC2 (0x03) matching stock 4.14 leds-lm36273.c.
 */
static int chopin_write_level(struct chopin_light *l, u8 reg, u8 val)
{
	void __iomem *b = l->base;
	u16 status;
	int ret;

	if (reg != 3 && reg != 4 && reg != 5 && reg != 8)
		return -EINVAL;
	ret = chopin_fifo_prepare(b);
	if (ret)
		return ret;
	writew(BIT(5) | BIT(3), b + CONTROL);
	writew(0x11 << 1, b + SLAVE_ADDR);
	writew(0x1ff, b + INTR_STAT);
	writew(1, b + FIFO_CLR);
	writew(2, b + TX_LEN);
	writew(0, b + RX_LEN);
	writew(1, b + TRANS_LEN);
	writeb(reg, b + DATA_PORT);
	writeb(val, b + DATA_PORT);
	writew(1, b + START);
	ret = readw_poll_timeout_atomic(b + INTR_STAT, status,
					status & (XFER_ERR | COMPLETE), 2, 200);
	if (ret)
		ret = readw_poll_timeout(b + INTR_STAT, status,
					 status & (XFER_ERR | COMPLETE), 15, 30000);
	if (ret || (status & XFER_ERR)) {
		writew(1, b + SOFTRESET);
		return ret ?: -EREMOTEIO;
	}
	writew(status, b + INTR_STAT);
	return 0;
}

static int chopin_light_read(struct chopin_light *l, u16 *level)
{
	u16 low, high;
	int ret = chopin_fifo_read(l->dev, l->base, 0x11, 4, false, &low);

	if (!ret)
		ret = chopin_fifo_read(l->dev, l->base, 0x11, 5, false, &high);
	if (!ret)
		*level = (high << 3) | (low & 7);
	return ret;
}

static int chopin_light_set(struct led_classdev *led, enum led_brightness value)
{
	struct chopin_light *l = container_of(led, struct chopin_light, led);
	u16 hw_target, old_hw, actual;
	int ret = 0;

	if (value > CHOPIN_BL_LEVEL_MAX)
		return -EINVAL;
	/* Map 0..2047 through stock 4.14 K10A LM36273 exponential curve so
	 * 0%-100% brightness matches stock 4.14 identically.
	 */
	hw_target = bl_level_remap[value];
	guard(mutex)(&l->lock);
	if (hw_target == l->hw_level && (!!value) == l->bl_enabled) {
		l->applied = value;
		WRITE_ONCE(chopin_bl_level, value);
		return 0;
	}
	ret = clk_prepare_enable(l->clk);
	if (ret)
		return ret;
	old_hw = l->hw_level;
	if (hw_target != old_hw) {
		ret = chopin_write_level(l, 4, hw_target & 7);
		if (!ret)
			ret = chopin_write_level(l, 5, hw_target >> 3);
		if (!ret)
			ret = chopin_light_read(l, &actual);
		if (ret || actual != hw_target) {
			chopin_write_level(l, 4, old_hw & 7);
			chopin_write_level(l, 5, old_hw >> 3);
			ret = ret ?: -EIO;
			goto out;
		}
		l->hw_level = actual;
	}
	/* Match stock 4.14 leds-lm36273.c: disable BL sinks on 0, re-enable on >0. */
	if (value == 0 && l->bl_enabled) {
		ret = chopin_write_level(l, 8, 0x00);
		if (!ret)
			l->bl_enabled = false;
	} else if (value > 0 && !l->bl_enabled) {
		ret = chopin_write_level(l, 8, 0x17);
		if (!ret)
			ret = chopin_write_level(l, 3, 0xcd);
		if (!ret)
			l->bl_enabled = true;
	}
	if (!ret) {
		l->applied = value;
		WRITE_ONCE(chopin_bl_level, value);
		dev_info_ratelimited(l->dev, "chopin brightness requested=%u verified=%u\n",
			value, l->hw_level);
	}
out:
	clk_disable_unprepare(l->clk);
	return ret;
}

static enum led_brightness chopin_light_get(struct led_classdev *led)
{
	struct chopin_light *l = container_of(led, struct chopin_light, led);

	guard(mutex)(&l->lock);
	return l->applied;
}

static void chopin_unregister_leds(void *data)
{
	platform_device_unregister(data);
}

/* A second, opt-in diagnostic on the independent I2C6 bus. Select only
 * LM36273 brightness/configuration registers, never fault latches, bias
 * voltages, other I2C6 clients or DMA. Leave LK's pin configuration intact.
 */
static int chopin_bl_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct platform_device *leds;
	struct chopin_light *l;
	static const u8 sel[] = { 1, 2, 3, 4, 5, 8, 9 };
	struct device_node *child;
	struct resource *res;
	void __iomem *base;
	struct clk *clk;
	u16 bytes[ARRAY_SIZE(sel)];
	u32 addr;
	int i, ret;

	if (!of_machine_is_compatible("mediatek,MT6893"))
		return -ENODEV;
	child = of_get_compatible_child(dev->of_node, "mediatek,i2c_lcd_bias");
	if (!child)
		return -ENODEV;
	ret = of_property_read_u32(child, "reg", &addr);
	of_node_put(child);
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (ret || addr != 0x11 || !res || res->start != 0x11f01000 ||
	    resource_size(res) != SZ_4K)
		return -EINVAL;
	base = devm_ioremap_resource(dev, res);
	if (IS_ERR(base))
		return PTR_ERR(base);
	clk = devm_clk_get(dev, "main");
	if (IS_ERR(clk))
		return dev_err_probe(dev, PTR_ERR(clk), "I2C6 clock\n");
	ret = clk_prepare_enable(clk);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(sel); i++) {
		ret = chopin_fifo_read(dev, base, addr, sel[i], false, &bytes[i]);
		if (ret)
			break;
	}
	clk_disable_unprepare(clk);
	if (ret)
		return dev_err_probe(dev, ret, "I2C6 display telemetry failed\n");
	dev_info(dev, "chopin light rev=%02x config=%02x/%02x level=%u enable=%02x bias=%02x\n",
		 bytes[0], bytes[1], bytes[2], (bytes[3] & 7) | (bytes[4] << 3),
		 bytes[5], bytes[6]);
	bool native_drm = of_property_read_bool(of_root, "xiaomi,chopin-native-drm");

	if (!of_property_read_bool(dev->of_node, "xiaomi,chopin-light-control") && !native_drm)
		return 0;
	if (!native_drm &&
	    (bytes[0] != 5 || bytes[1] != 0x60 || bytes[2] != 0xcd ||
	     bytes[3] != 2 || bytes[4] != 158 || bytes[5] != 0x17 || bytes[6] != 0x9e))
		return dev_err_probe(dev, -ENODEV, "unexpected LK backlight profile\n");
	l = devm_kzalloc(dev, sizeof(*l), GFP_KERNEL);
	if (!l)
		return -ENOMEM;
	l->dev = dev;
	l->base = base;
	l->clk = clk;
	mutex_init(&l->lock);
	l->hw_level = (bytes[3] & 7) | (bytes[4] << 3);
	l->bl_enabled = (bytes[5] == 0x17);
	l->applied = 285; /* bl_level_remap[285] == 1266 (LK boot level) */
	if (!native_drm) {
		l->led.name = "lcd-backlight";
		l->led.max_brightness = CHOPIN_BL_LEVEL_MAX;
		l->led.brightness = l->applied;
		WRITE_ONCE(chopin_bl_level, l->applied);
		l->led.brightness_set_blocking = chopin_light_set;
		l->led.brightness_get = chopin_light_get;
		l->led.flags = LED_RETAIN_AT_SHUTDOWN;
		/* Use the MTK LED class path used by the stock Lights HAL and policy. */
		leds = platform_device_register_simple("mtk-leds", PLATFORM_DEVID_NONE, NULL, 0);
		if (IS_ERR(leds))
			return PTR_ERR(leds);
		ret = devm_add_action_or_reset(dev, chopin_unregister_leds, leds);
		if (ret)
			return ret;
		ret = devm_led_classdev_register(&leds->dev, &l->led);
		if (ret)
			return ret;
	}
#if IS_ENABLED(CONFIG_SND_SOC_CS35L41_I2C)
	ret = chopin_add_amp_bus(l);
	if (ret)
		dev_err(dev, "speaker bus unavailable: %d\n", ret);
#endif
	return 0;
}

static const struct of_device_id bl_match[] = {
	{ .compatible = "xiaomi,chopin-i2c6-observe" }, {}
};

static struct platform_driver bl_driver = {
	.probe = chopin_bl_probe,
	.driver = {
		.name = "chopin-i2c6-observe",
		.of_match_table = bl_match,
	},
};
#ifdef MODULE
/* Keep the gauge and panel together. Neither may disappear during a session. */
static struct platform_driver * const chopin_drivers[] = {
	&gauge_driver, &bl_driver,
};

static int __init chopin_power_init(void)
{
	return platform_register_drivers(chopin_drivers, ARRAY_SIZE(chopin_drivers));
}
module_init(chopin_power_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin fuel gauge and K10A backlight");
#else
builtin_platform_driver(bl_driver);
#endif
