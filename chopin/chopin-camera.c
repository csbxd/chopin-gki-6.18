// SPDX-License-Identifier: GPL-2.0-only
/*
 * K10A sensor identification. The four chip IDs, rails and order are
 * taken from the paired MT6893 v1_1 sensor sources. There is no streaming,
 * arbitrary chip command, calibration write or ISP DMA interface here.
 */
#include <linux/bitfield.h>
#include <linux/capability.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/uaccess.h>

#define CAM_IO_UV	1800000
#define WL_EN		0x0e
#define WL_SEL(i)	(3 + (i))
#define CAMTG_MASK	0x87
#define CAMTG_GATE	BIT(7)
#define CAMTG_24M	1

enum action { CORE, ANALOG, IO, PDN, MCLK, RST };
struct timing {
	u8 action, delay_ms;
};

struct sensor {
	const char *name;
	u16 id, id_reg, mux;
	u8 addr, wl, dvdd, avdd, vsel, shift, update, bit;
	struct timing sequence[5];
};

/* Sensor mux pin numbers select CMMCLK0,4,3,2, in camera slot order.
 * CMMCLK4 uses UPDATE2 bit 0 on the shipping MT6885 clock implementation.
 * Never program WL2 output 1, which supplies the K10A display.
 */
static const struct sensor sensors[] = {
	{ "main", 0x6442, 0x300b, 0x60, 0x10, 0, 1, 2, 84, 16, 4, 22,
	  { {IO, 0}, {ANALOG, 0}, {CORE, 2}, {MCLK, 2}, {RST, 5} } },
	{ "front", 0x1641, 0x300b, 0x100, 0x10, 0, 0, 3, 100, 8, 12, 0,
	  { {IO, 0}, {CORE, 0}, {ANALOG, 2}, {MCLK, 2}, {RST, 5} } },
	{ "macro", 0x02e0, 0xf0, 0x70, 0x37, 1, 0, 2, 0, 8, 4, 25,
	  { {IO, 1}, {PDN, 1}, {ANALOG, 2}, {MCLK, 1}, {RST, 5} } },
	{ "wide", 0x0355, 0x16, 0x70, 0x1a, 1, 0, 2, 100, 0, 4, 24,
	  { {ANALOG, 0}, {CORE, 0}, {IO, 2}, {MCLK, 3}, {RST, 5} } },
};

struct id_result {
	int result, cleanup;
	u16 id;
	unsigned int tests, step;
};

struct cam {
	struct mutex lock;
	struct regulator *io;
	struct gpio_desc *reset[ARRAY_SIZE(sensors)], *macro;
	struct pinctrl *pins;
	struct pinctrl_state *standby, *mck[ARRAY_SIZE(sensors)];
	struct pinctrl_state *mck8[2];
	bool request8[2];
	u32 applied8;
	struct regmap *top;
	void __iomem *pll;
	struct device *dev;
	struct receiver *receiver;
	bool fault, occupied;
	struct id_result sample[ARRAY_SIZE(sensors)];
};

struct attempt {
	struct cam *cam;
	const struct sensor *sensor;
	struct i2c_client *rail, *chip;
	struct gpio_desc *reset;
	struct pinctrl_state *mck;
	u8 original_en, original_sel[4], original_clk;
	u8 touched;
	bool clock_owned, io_owned, pdn_high, released, retain;
	struct i2c_client *cal;
	u16 cal_offset, cal_size;
	u8 *cal_data;
};

static struct i2c_client *find_client(struct cam *cam, const char *prop, int i)
{
	struct device_node *node = of_parse_phandle(cam->dev->of_node, prop, i);
	struct i2c_client *cl;

	if (!node)
		return NULL;
	cl = of_find_i2c_device_by_node(node);
	of_node_put(node);
	return cl;
}

static int check_wl(struct attempt *a, u8 mask)
{
	int val = i2c_smbus_read_byte_data(a->rail, WL_EN);

	if (val < 0)
		return val;
	return val == mask ? 0 : -EIO;
}

static int wl_set(struct attempt *a, int reg, u8 data)
{
	int rc;

	if (a->sensor->wl && reg == WL_SEL(1))
		return -EPERM;
	if (reg == WL_EN && a->sensor->wl && ((data ^ a->original_en) & BIT(1)))
		return -EPERM;
	rc = i2c_smbus_write_byte_data(a->rail, reg, data);
	if (rc)
		return rc;
	rc = i2c_smbus_read_byte_data(a->rail, reg);
	return rc < 0 ? rc : rc == data ? 0 : -EIO;
}

static int wl_up(struct attempt *a, u8 channel, u8 code)
{
	int rc;

	if (channel >= 4 || (a->sensor->wl && channel == 1) ||
	    ((channel <= 1) ? code != 84 && code != 100 : code != 128))
		return -EINVAL;
	rc = check_wl(a, a->original_en | a->touched);
	if (rc)
		return rc;
	a->touched |= BIT(channel);
	if (a->original_sel[channel] != code) {
		rc = wl_set(a, WL_SEL(channel), code);
		if (rc)
			return rc;
	}
	return wl_set(a, WL_EN, a->original_en | a->touched);
}

static int wl_down(struct attempt *a, u8 channel)
{
	int val, rc;

	if (!(a->touched & BIT(channel)))
		return 0;
	val = i2c_smbus_read_byte_data(a->rail, WL_EN);
	if (val < 0)
		return val;
	if ((val & ~a->touched) != a->original_en)
		return -EIO;
	if (val & BIT(channel)) {
		rc = wl_set(a, WL_EN, val & ~BIT(channel));
		if (rc)
			return rc;
	}
	a->touched &= ~BIT(channel);
	return wl_set(a, WL_SEL(channel), a->original_sel[channel]);
}

static int mux_read(struct cam *cam, const struct sensor *s, u8 *bits)
{
	u32 val;
	int rc = regmap_read(cam->top, s->mux, &val);

	if (!rc)
		*bits = (val >> s->shift) & CAMTG_MASK;
	return rc;
}

/* TOPCKGEN has independent write-one aliases. Never modify the adjacent
 * muxes, including the display, UART or MCU domains.
 */
static int mux_apply(struct attempt *a, u8 target)
{
	const struct sensor *s = a->sensor;
	struct regmap *top = a->cam->top;
	u8 after;
	int rc;

	rc = regmap_write(top, s->mux + 4, (u32)CAMTG_GATE << s->shift);
	if (!rc)
		rc = regmap_write(top, s->mux + 8, 7U << s->shift);
	if (!rc && (target & 7))
		rc = regmap_write(top, s->mux + 4, (u32)(target & 7) << s->shift);
	if (!rc && !(target & CAMTG_GATE))
		rc = regmap_write(top, s->mux + 8, (u32)CAMTG_GATE << s->shift);
	if (!rc)
		rc = regmap_write(top, s->update, BIT(s->bit));
	udelay(10);
	if (!rc)
		rc = mux_read(a->cam, s, &after);
	return rc ? rc : after == target ? 0 : -EIO;
}

static unsigned int mclk_parent_khz(struct cam *cam)
{
	u32 c = readl(cam->pll + 0x30c);
	u32 post = FIELD_GET(GENMASK(26, 24), c);

	if (!(readl(cam->pll + 0x308) & 1) || post > 4)
		return 0;
	return ((c & GENMASK(21, 0)) * 26000ULL) >> (14 + post);
}

static int start_step(struct attempt *a, u8 what)
{
	struct cam *cam = a->cam;
	const struct sensor *s = a->sensor;
	int rc;

	switch (what) {
	case IO:
		rc = regulator_enable(cam->io);
		if (rc)
			return rc;
		a->io_owned = true;
		return regulator_get_voltage(cam->io) == CAM_IO_UV ? 0 : -EIO;
	case ANALOG:
		return wl_up(a, s->avdd, 128);
	case CORE:
		return wl_up(a, s->dvdd, s->vsel);
	case PDN:
		gpiod_set_value_cansleep(cam->macro, 1);
		a->pdn_high = true;
		return 0;
	case MCLK:
		a->clock_owned = true;
		rc = mux_apply(a, CAMTG_24M);
		return rc ? rc : pinctrl_select_state(cam->pins, a->mck);
	case RST:
		gpiod_set_value_cansleep(a->reset, 0);
		a->released = true;
		return 0;
	default:
		return -EINVAL;
	}
}

static int stop_step(struct attempt *a, u8 what)
{
	struct cam *cam = a->cam;
	int rc, other;

	switch (what) {
	case RST:
		if (a->released)
			gpiod_set_value_cansleep(a->reset, 1);
		return 0;
	case MCLK:
		if (!a->clock_owned)
			return 0;
		rc = pinctrl_select_state(cam->pins, cam->standby);
		other = mux_apply(a, a->original_clk);
		return rc ?: other;
	case CORE:
		return wl_down(a, a->sensor->dvdd);
	case ANALOG:
		return wl_down(a, a->sensor->avdd);
	case PDN:
		if (a->pdn_high)
			gpiod_set_value_cansleep(cam->macro, 0);
		return 0;
	case IO:
		return a->io_owned ? regulator_disable(cam->io) : 0;
	default:
		return -EINVAL;
	}
}

static int read_identity(struct attempt *a, u16 *id)
{
	u16 reg = a->sensor->id_reg;
	u8 result[2] = {};
	int i, rc;

	for (i = 0; i < 2; i++, reg++) {
		u8 address[] = { reg >> 8, reg };
		bool one = a->sensor->addr == 0x37;
		struct i2c_msg msg[] = {
			{ .addr = a->chip->addr, .buf = address + one, .len = one ? 1 : 2 },
			{ .addr = a->chip->addr, .buf = &result[i], .len = 1, .flags = I2C_M_RD },
		};

		rc = i2c_transfer(a->chip->adapter, msg, ARRAY_SIZE(msg));
		if (rc != ARRAY_SIZE(msg))
			return rc < 0 ? rc : -EIO;
	}
	*id = (result[0] << 8) | result[1];
	return *id == a->sensor->id ? 0 : -ENODEV;
}

/* The native sensor driver reads its calibration while powered. Read
 * only the slice the paired HAL requested. An AP FIFO transfer never
 * includes a payload in its address phase.
 */
static int read_calibration(struct attempt *a)
{
	u16 done = 0;

	if (a->cal->adapter != a->chip->adapter || a->cal->dev.driver ||
	    !a->cal_data || !a->cal_size || a->cal_offset + a->cal_size > 16384)
		return -EINVAL;
	while (done < a->cal_size) {
		u16 reg = a->cal_offset + done;
		u16 left = a->cal_size - done;
		u8 addr[] = { reg >> 8, reg };
		struct i2c_msg req[] = {
			{ .addr = a->cal->addr, .len = 2, .buf = addr },
			{ .addr = a->cal->addr, .len = left < 4 ? left : 4,
			  .flags = I2C_M_RD, .buf = a->cal_data + done },
		};
		int rc = i2c_transfer(a->cal->adapter, req, ARRAY_SIZE(req));

		if (rc != ARRAY_SIZE(req))
			return rc < 0 ? rc : -EIO;
		done += req[1].len;
	}
	return 0;
}

static int sensor_release(struct attempt *a, struct id_result *r)
{
	struct cam *cam = a->cam;
	const struct sensor *s = a->sensor;
	int i, undone;
	u8 clk;

	for (i = ARRAY_SIZE(s->sequence) - 1; i >= 0; --i) {
		undone = stop_step(a, s->sequence[i].action);
		if (undone && !r->cleanup)
			r->cleanup = undone;
		usleep_range(1000, 1500);
	}
	if (mux_read(cam, s, &clk) || clk != a->original_clk || a->touched ||
	    check_wl(a, a->original_en) || regulator_is_enabled(cam->io))
		r->cleanup = -EIO;
	for (i = 0; i < 4; i++)
		if (i2c_smbus_read_byte_data(a->rail, WL_SEL(i)) != a->original_sel[i])
			r->cleanup = -EIO;
	if (r->cleanup) {
		cam->fault = true;
		return r->cleanup;
	}
	return 0;
}

static int sensor_cycle(struct attempt *a, struct id_result *r)
{
	struct cam *cam = a->cam;
	const struct sensor *s = a->sensor;
	int rc, i, val;
	unsigned int parent = mclk_parent_khz(cam);

	r->step = 1;
	if (a->rail->addr != 0x28 || a->chip->addr != s->addr ||
	    a->rail->dev.driver || a->chip->dev.driver)
		return -EBUSY;
	if (parent < 2495900 || parent > 2496100)
		return -ERANGE;
	if (regulator_is_enabled(cam->io) || regulator_get_voltage(cam->io) != CAM_IO_UV)
		return -EBUSY;
	rc = mux_read(cam, s, &a->original_clk);
	if (rc)
		return rc;
	r->step = 2;
	val = i2c_smbus_read_byte_data(a->rail, WL_EN);
	if (val < 0)
		return val;
	a->original_en = val;
	if (val & (s->wl ? 0x05 : 0x0f))
		return -EBUSY;
	for (i = 0; i < 4; i++) {
		val = i2c_smbus_read_byte_data(a->rail, WL_SEL(i));
		if (val < 0)
			return val;
		a->original_sel[i] = val;
	}
	r->step = 3;
	for (i = 0; i < ARRAY_SIZE(sensors); ++i) {
		rc = gpiod_direction_output(cam->reset[i], 1);
		if (rc)
			return rc;
	}
	rc = gpiod_direction_output(cam->macro, 0);
	if (rc)
		return rc;
	rc = pinctrl_select_state(cam->pins, cam->standby);
	if (rc)
		return rc;
	usleep_range(2000, 2500);
	for (i = 0; i < ARRAY_SIZE(s->sequence); i++) {
		const struct timing *step = &s->sequence[i];

		r->step = 4 + i;
		rc = start_step(a, step->action);
		if (rc)
			break;
		if (step->delay_ms)
			usleep_range(step->delay_ms * 1000, step->delay_ms * 1000 + 500);
	}
	if (!rc) {
		r->step = 9;
		rc = read_identity(a, &r->id);
		if (!rc && a->cal)
			rc = read_calibration(a);
	}
	if (!rc && a->retain) {
		cam->occupied = true;
		return 0;
	}
	return sensor_release(a, r) ?: rc;
}

static struct pinctrl_state *select_clock_pin(struct cam *cam, unsigned int i)
{
	if (i < ARRAY_SIZE(cam->request8) && cam->request8[i])
		return cam->mck8[i];
	return cam->mck[i];
}

static int identify_slot(struct cam *cam, int i)
{
	struct attempt a = { .cam = cam };
	struct id_result *r;

	lockdep_assert_held(&cam->lock);
	if (i < 0 || i >= ARRAY_SIZE(sensors))
		return -EINVAL;
	if (cam->fault)
		return -EIO;
	r = &cam->sample[i];
	if (r->tests && !r->result)
		return 0;
	if (cam->occupied)
		return -EBUSY;
	if (r->tests >= 2)
		return -EALREADY;
	r->tests++;
	r->id = r->step = r->cleanup = 0;
	a.sensor = &sensors[i];
	a.mck = select_clock_pin(cam, i);
	a.reset = cam->reset[i];
	a.rail = find_client(cam, "xiaomi,regulators", a.sensor->wl);
	a.chip = find_client(cam, "xiaomi,sensors", i);
	r->result = a.rail && a.chip ? sensor_cycle(&a, r) : -ENXIO;
	if (a.rail)
		put_device(&a.rail->dev);
	if (a.chip)
		put_device(&a.chip->dev);
	return r->result;
}

static ssize_t identify_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct cam *cam = dev_get_drvdata(dev);
	int i, rc;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	guard(mutex)(&cam->lock);
	for (i = 0; i < ARRAY_SIZE(sensors); i++)
		if (sysfs_streq(buf, sensors[i].name))
			break;
	rc = identify_slot(cam, i);
	return rc ? (ssize_t)rc : (ssize_t)count;
}

static ssize_t identify_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cam *cam = dev_get_drvdata(dev);
	int n, i;

	guard(mutex)(&cam->lock);
	n = sysfs_emit(buf, "parent_khz=%u vio_uv=%d vio_on=%d fault=%u\n",
		       mclk_parent_khz(cam), regulator_get_voltage(cam->io),
		       regulator_is_enabled(cam->io), cam->fault);
	for (i = 0; i < ARRAY_SIZE(sensors); ++i) {
		struct id_result *r = &cam->sample[i];
		u8 bits = 0xff;

		mux_read(cam, &sensors[i], &bits);
		n += sysfs_emit_at(buf, n,
				   "%s clock=%02x tests=%u step=%u id=%04x status=%d cleanup=%d\n",
				   sensors[i].name, bits, r->tests, r->step, r->id,
				   r->result, r->cleanup);
	}
	return n;
}
static struct device_attribute dev_attr_identify = __ATTR(identify, 0600, identify_show, identify_store);
#include "chopin-receiver.h"
static struct attribute *cam_attrs[] = {
	&dev_attr_identify.attr, &dev_attr_receiver.attr, &dev_attr_memory.attr,
	&dev_attr_raw.attr, &dev_attr_mdp_plan.attr, &dev_attr_mdp_input.attr, NULL
};
ATTRIBUTE_GROUPS(cam);

static int cam_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct cam *cam;
	int i;

	if (!of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-vm-session"))
		return -ENODEV;
	cam = devm_kzalloc(dev, sizeof(*cam), GFP_KERNEL);
	if (!cam)
		return -ENOMEM;
	cam->dev = dev;
	mutex_init(&cam->lock);
	cam->io = devm_regulator_get_optional(dev, "io");
	if (IS_ERR(cam->io))
		return dev_err_probe(dev, PTR_ERR(cam->io), "VCAMIO unavailable\n");
	cam->top = syscon_regmap_lookup_by_phandle(dev->of_node, "xiaomi,top");
	if (IS_ERR(cam->top))
		return dev_err_probe(dev, PTR_ERR(cam->top), "missing TOPCKGEN\n");
	cam->pll = devm_ioremap(dev, 0x1000c000, 0xe00);
	if (!cam->pll)
		return -ENOMEM;
	cam->pins = devm_pinctrl_get(dev);
	if (IS_ERR(cam->pins))
		return PTR_ERR(cam->pins);
	cam->standby = pinctrl_lookup_state(cam->pins, "standby");
	if (IS_ERR(cam->standby))
		return PTR_ERR(cam->standby);
	for (i = 0; i < ARRAY_SIZE(sensors); i++) {
		cam->reset[i] = devm_gpiod_get_index(dev, "reset", i, GPIOD_ASIS);
		if (IS_ERR(cam->reset[i]))
			return dev_err_probe(dev, PTR_ERR(cam->reset[i]), "reset %d\n", i);
		cam->mck[i] = pinctrl_lookup_state(cam->pins, sensors[i].name);
		if (IS_ERR(cam->mck[i]))
			return dev_err_probe(dev, PTR_ERR(cam->mck[i]), "mclk %d\n", i);
	}
	cam->macro = devm_gpiod_get(dev, "macro-enable", GPIOD_ASIS);
	for (i = 0; i < ARRAY_SIZE(cam->mck8); i++) {
		cam->mck8[i] = pinctrl_lookup_state(cam->pins, i ? "front8" : "main8");
		if (IS_ERR(cam->mck8[i]))
			return dev_err_probe(dev, PTR_ERR(cam->mck8[i]), "8 mA mclk %d\n", i);
	}
	if (IS_ERR(cam->macro))
		return PTR_ERR(cam->macro);
	platform_set_drvdata(pdev, cam);
	return receiver_register(cam);
}

static const struct of_device_id cam_ids[] = {
	{ .compatible = "xiaomi,chopin-camera-id-v1" }, {}
};
MODULE_DEVICE_TABLE(of, cam_ids);
static struct platform_driver cam_driver = {
	.probe = cam_probe,
	.driver = { .name = "chopin-camera-id", .of_match_table = cam_ids,
		    .dev_groups = cam_groups, .suppress_bind_attrs = true },
};
static struct platform_driver * const camera_drivers[] = { &endpoint_driver, &cam_driver };

static int __init camera_init(void)
{
	return platform_register_drivers(camera_drivers, ARRAY_SIZE(camera_drivers));
}
module_init(camera_init);

static void __exit camera_exit(void)
{
	platform_unregister_drivers(camera_drivers, ARRAY_SIZE(camera_drivers));
}
module_exit(camera_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("K10A bounded camera power and chip identification");
