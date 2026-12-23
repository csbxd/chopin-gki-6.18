// SPDX-License-Identifier: GPL-2.0-only
/* K10A camera, verified ISP6s/CCU bring-up and native sensor ABI. */
#include <linux/bitfield.h>
#include <linux/capability.h>
#include <linux/completion.h>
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
#include <linux/pm.h>
#include <linux/suspend.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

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
	struct cam_boot *boot;
	bool fault, occupied, pm_suspended_live, suspend_preparing;
	struct notifier_block pm_nb;
	bool pm_nb_registered;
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
	u32 video_mode, min_lines;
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

/* The receiver and all its subdevices are compiled into this module. Install
 * the HAL open gate before misc_register() publishes any of their minors.
 */
static int cam_pm_restore_locked(struct cam *cam);

static int cam_register_node(struct miscdevice *node);
#define misc_register(node) cam_register_node(node)
#include "chopin-receiver.h"
#undef misc_register

struct cam_boot {
	struct cam *cam;
	struct delayed_work work;
	struct completion done;
	unsigned long deadline;
};

struct cam_node_ops {
	struct file_operations ops;
	int (*open)(struct inode *, struct file *);
};

static int cam_node_open(struct inode *inode, struct file *file)
{
	const struct cam_node_ops *ops = container_of(file->f_op, struct cam_node_ops, ops);
	struct miscdevice *node = file->private_data;
	struct cam *cam = dev_get_drvdata(node->parent);

	/* misc_open holds misc_mtx. The worker never registers a device on
	 * that bus or waits for userspace. Bound the early-open wait anyway.
	 */
	if (camera_uid() && !completion_done(&cam->boot->done)) {
		long rc = wait_for_completion_killable_timeout(&cam->boot->done,
							      msecs_to_jiffies(15000));

		if (rc <= 0)
			return rc ?: -EAGAIN;
	}
	if (camera_uid() && READ_ONCE(cam->pm_suspended_live)) {
		guard(mutex)(&cam->lock);
		if (cam->pm_suspended_live) {
			int rc = cam_pm_restore_locked(cam);

			if (rc)
				return rc;
		}
	}
	return ops->open(inode, file);
}

/* The paired sensor tables select the CSI PLL, lanes, binning and line
 * length. SET_MAX_FRAME_RATE_BY_SCENARIO adjusts frame length in tenths
 * of fps, e.g. 120 fps in the OV64B40 240 fps mode needs 2500 lines.
 * Keep the requested floor with this open sensor, never across sessions.
 */
static int cam_video_floor(struct receiver *r, const struct camera_feature *q)
{
	const struct sensor_scenario *mode;
	u64 args[2];
	u32 size, lines, line_length;
	int rc;

	if (get_user(size, (u32 __user *)u64_to_user_ptr(q->size)))
		return -EFAULT;
	if (size < sizeof(args))
		return -EMSGSIZE;
	if (copy_from_user(args, u64_to_user_ptr(q->result), sizeof(args)))
		return -EFAULT;
	if (args[0] >= ARRAY_SIZE(sensor_modes[0]) || args[1] > 2400)
		return -EINVAL;
	r->scalars++;
	mode = &sensor_modes[q->slot][args[0]];
	if (mode->fps10 < 600 && args[0] != 2)
		return 0;
	line_length = mode->period & 0xffff;
	if (!line_length || !mode->fps10)
		return -EINVAL;
	lines = mode->period >> 16;
	if (args[1])
		lines = max(lines, (mode->pclk / (u32)args[1]) * 10 / line_length);
	lines = ALIGN(lines, 2);
	if (lines > (q->slot ? 0x7fe9 : 0xffffe9))
		return -ERANGE;

	/* A shorter frame must wait for AE to supply a safe shutter. */
	if (r->mode_set && r->scenario[q->slot] == args[0] && lines > r->frame_lines) {
		rc = ov_group(r, lines, 0);
		if (rc)
			return rc;
		r->frame_lines = lines;
	}
	r->held->video_mode = args[0];
	r->held->min_lines = lines;
	return 0;
}

static int cam_video_exposure(struct receiver *r, const struct camera_feature *q)
{
	u32 size, exposure, lines;
	int rc;

	if (get_user(size, (u32 __user *)u64_to_user_ptr(q->size)) || size < sizeof(u32) ||
	    get_user(exposure, (u32 __user *)u64_to_user_ptr(q->result)))
		return -EFAULT;
	/* Preserve the stock sensor margins and the OV16 long-shutter path. */
	if (q->slot && exposure > 0x2000)
		return ov_exposure(r, exposure);
	exposure = clamp_t(u32, exposure, 8, 0xffffe9 - 24);
	if (!q->slot)
		exposure &= ~1U;
	lines = max(r->held->min_lines, ALIGN(exposure + (q->slot ? 8 : 24), 2));
	rc = ov_group(r, lines, 0);
	if (!rc)
		rc = ov_group(r, lines, exposure);
	if (!rc) {
		r->frame_lines = lines;
		r->exposures++;
	}
	return rc;
}

static long cam_video_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct receiver *r = file->private_data;
	struct camera_feature q;
	int rc;

	if (cmd != KD_FEATURE || !camera_uid())
		return kd_ioctl(file, cmd, arg);
	if (copy_from_user(&q, (void __user *)arg, sizeof(q)))
		return -EFAULT;
	if (q.slot >= 2 || (q.number != KD_SET_MAX_FPS && q.number != KD_EXPOSURE))
		return kd_ioctl(file, cmd, arg);

	scoped_guard(mutex, &r->cam->lock) {
		if (r->held && r->owner == file && r->held_slot == q.slot &&
		    (r->visible & BIT(q.slot)) && r->live && !r->cam->fault && sen_live(r)) {
			r->last_kd = _IOC_NR(cmd);
			r->last_feature = q.number;
			if (q.number == KD_SET_MAX_FPS)
				return cam_video_floor(r, &q);
			if (r->held->video_mode != r->scenario[q.slot] ||
			    r->held->min_lines <= (sensor_modes[q.slot][r->scenario[q.slot]].period >> 16))
				return ov_set_control(r, file, &q);
			r->last_control = q.number;
			rc = cam_video_exposure(r, &q);
			if (rc)
				r->output_error = rc;
			return rc;
		}
	}
	return kd_ioctl(file, cmd, arg);
}

static int cam_register_node(struct miscdevice *node)
{
	struct cam *cam = dev_get_drvdata(node->parent);
	struct cam_node_ops *ops;

	/* /dev/ion is shared with non-camera clients and is also registered
	 * again by explicit diagnostic sessions after "off".
	 */
	if (!cam->boot || node->fops == &cam_heap_ops || !node->fops->open)
		return misc_register(node);
	ops = devm_kzalloc(node->parent, sizeof(*ops), GFP_KERNEL);
	if (!ops)
		return -ENOMEM;
	ops->ops = *node->fops;
	ops->open = ops->ops.open;
	ops->ops.open = cam_node_open;
	if (node->fops == &kd_ops)
		ops->ops.unlocked_ioctl = cam_video_ioctl;
	node->fops = &ops->ops;
	return misc_register(node);
}

static bool cam_supplier_bound(const char *path)
{
	struct device_node *np = of_find_node_by_path(path);
	struct platform_device *pdev;
	bool bound = false;

	if (!np)
		return false;
	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev)
		return false;
	if (device_trylock(&pdev->dev)) {
		bound = device_is_bound(&pdev->dev);
		device_unlock(&pdev->dev);
	}
	put_device(&pdev->dev);
	return bound;
}

static int cam_boot_ready(struct receiver *r)
{
	struct cam_control *c = r->ccu;
	struct dma_heap *heap;
	int rc;

	lockdep_assert_held(&r->cam->lock);
	/* Normally ccu_setup() already pinned the authenticated ramdisk
	 * image. Retry only absence, never a malformed or mismatched image.
	 */
	if (!c->fw) {
		if (c->load_error != -ENOENT)
			return c->load_error ?: -ENODATA;
		rc = request_firmware_direct(&c->fw, K10A_CCU_FW, r->cam->dev);
		if (rc == -ENOENT)
			rc = request_firmware_direct(&c->fw, "lib3a.ccu", r->cam->dev);
		if (rc)
			return rc == -ENOENT ? -EAGAIN : rc;
		rc = ccu_verify_blob(c->fw);
		if (rc)
			ccu_free_fw(c);
		else
			rc = devm_add_action_or_reset(r->cam->dev, ccu_free_fw, c);
		c->load_error = rc;
		if (rc)
			return rc;
		c->bytes = c->fw->size;
	}
	heap = dma_heap_find("system");
	if (!heap)
		return -EAGAIN;
	dma_heap_put(heap);

	/* Only sample the always-on SPM and PLL here. The normal RAW route
	 * checks verify the display gates and shared page table under power.
	 */
	if (!domain_is(r, CAM_PARENTS | CAM_MAIN | CAM_RAW, CAM_PARENTS) ||
	    (readl(r->spm + 0x350) & 0x111f) != 0xd ||
	    (readl(r->spm + 0x34c) & 0x111f) != 0xd ||
	    tvd_rate_khz(r->cam) != 594000 || mclk_parent_khz(r->cam) != 2496000)
		return -EAGAIN;
	return 0;
}

/* Run the same cold inspection and two RAW power cycles as the diagnostic
 * attributes. No access to the display or an endpoint precedes its vote.
 */
static int cam_boot_memory(struct receiver *r)
{
	struct cam_mdp *m = r->mdp;
	struct cam_raw *s = r->raw;
	int rc;

	rc = receiver_vote(r, true);
	if (!rc)
		rc = receiver_vote(r, false);
	if (rc)
		return rc;
	r->proven = true;

	rc = mdp_wake(m);
	if (!rc)
		rc = mdp_quiesce(m);
	if (rc)
		return m->last = rc;
	m->inspected = true;
	rc = mdp_wake(m);
	if (rc)
		return m->last = rc;
	rc = mdp_endpoint_start(m);
	if (!rc)
		rc = mdp_selftest(m);
	rc = mdp_endpoint_stop(m) ?: rc;
	rc = mdp_quiesce(m) ?: rc;
	m->last = rc;
	if (rc)
		return rc;
	m->test_ok = true;

	rc = raw_trial(s);
	if (!rc)
		rc = raw_trial(s);
	s->last = rc;
	if (rc)
		return rc;
	s->qualified = true;
	rc = raw_route_trial(s);
	s->route_error = rc;
	s->routes_ok = !rc;
	return rc;
}

static int cam_boot_live(struct receiver *r)
{
	int rc;

	if (!r->irq->checked || !r->images->verified || !r->dip->verified ||
	    !r->rsc->verified || !r->link->verified || r->link->on ||
	    !r->ccu->core->service->complete || !r->heap->online)
		return -EHOSTDOWN;
	rc = raw_session_start(r->raw, false);
	if (rc)
		return rc;
	rc = image_start(r->images, false);
	if (rc)
		goto stop_raw;
	rc = ccu_attach(r->ccu, false);
	if (!rc)
		rc = isp_irq_open(r, false);
	if (rc) {
		if (!r->cam->fault && r->ccu->refs)
			rc = ccu_detach(r->ccu) ?: rc;
		if (!r->cam->fault)
			rc = image_stop(r->images) ?: rc;
		goto stop_raw;
	}

	/* receiver_register already brought the heap online. Don't re-enter
	 * misc_register here. The HAL still owns sensor power and stream-on.
	 */
	r->heap->mdp = r->mdp;
	r->visible = GENMASK(3, 0);
	r->isp_enabled = true;
	r->dip->enabled = true;
	WRITE_ONCE(r->rsc->enabled, true);
	if (r->mfb)
		WRITE_ONCE(r->mfb->enabled, true);
	r->provider->active = true;
	r->live = true;
	r->execute = true;
	r->armed = true;
	return 0;

stop_raw:
	return r->cam->fault ? rc : raw_session_stop(r->raw) ?: rc;
}

static void cam_boot_work(struct work_struct *work)
{
	static const struct {
		const char *name;
		int (*run)(struct receiver *);
	} steps[] = {
		{ "power/memory/raw", cam_boot_memory },
		{ "ispcheck", isp_irq_trial },
		{ "imagecheck", image_trial },
		{ "dipcheck", dip_trial },
		{ "rsccheck", rsc_trial },
		{ "linkcheck", preview_trial },
		{ "ccumem", ccu_memory_trial },
		{ "ccuload", controller_load_trial },
		{ "ccuboot", controller_boot_trial },
		{ "live", cam_boot_live },
	};
	struct cam_boot *boot = container_of(to_delayed_work(work), struct cam_boot, work);
	struct cam *cam = boot->cam;
	struct receiver *r = cam->receiver;
	const char *stage = "suppliers";
	int rc = -EAGAIN, i;

	/* Never sleep on a supplier's probe mutex or wait with cam->lock held. */
	if (!cam_supplier_bound("/chopin-camera-id") ||
	    !cam_supplier_bound("/camera-mmu@1f027000") ||
	    !cam_supplier_bound("/camera-mmu@1411a000") ||
	    !cam_supplier_bound("/dispsys_config@14116000")) {
		dev_info_ratelimited(cam->dev, "camera auto-arm waiting suppliers: id=%d m4u=%d m4u0=%d disp=%d\n",
				     cam_supplier_bound("/chopin-camera-id"),
				     cam_supplier_bound("/camera-mmu@1f027000"),
				     cam_supplier_bound("/camera-mmu@1411a000"),
				     cam_supplier_bound("/dispsys_config@14116000"));
		goto retry;
	}

	scoped_guard(mutex, &cam->lock) {
		/* A manual power/arm/off before readiness owns this session. */
		if (r->proven || r->armed || !r->heap->online || cam->fault ||
		    r->held || r->domain_owned || r->discovery->users || r->ge_users)
			goto done;
		rc = cam_boot_ready(r);
		if (rc) {
			dev_info_ratelimited(cam->dev, "camera auto-arm waiting ready (%d): fw=%d sts=%x,%x spm=%x/%x tvd=%u mclk=%u\n",
					     rc, !!r->ccu->fw,
					     readl(r->spm + 0x16c), readl(r->spm + 0x170),
					     readl(r->spm + 0x350), readl(r->spm + 0x34c),
					     tvd_rate_khz(cam), mclk_parent_khz(cam));
			goto retry;
		}
		for (i = 0; i < ARRAY_SIZE(steps); i++) {
			stage = steps[i].name;
			rc = steps[i].run(r);
			if (rc || cam->fault) {
				rc = rc ?: -EIO;
				goto failed;
			}
		}
	}
	dev_info(cam->dev, "camera live, all sensor slots ready\n");
	goto done;

retry:
	if (rc == -EAGAIN && time_before(jiffies, boot->deadline)) {
		queue_delayed_work(system_freezable_wq, &boot->work, msecs_to_jiffies(100));
		return;
	}
failed:
	dev_err(cam->dev, "camera auto-arm stopped at %s (%d)\n", stage, rc);
done:
	complete_all(&boot->done);
}

static DEFINE_MUTEX(g_chopin_cam_lock);
static struct cam *g_chopin_cam;

int chopin_wl2866d2_dvdd2_set(bool on);
int chopin_wl2866d2_dvdd2_set(bool on)
{
	struct i2c_client *rail;
	int val, rc;

	guard(mutex)(&g_chopin_cam_lock);
	if (!g_chopin_cam)
		return -ENODEV;
	guard(mutex)(&g_chopin_cam->lock);
	rail = find_client(g_chopin_cam, "xiaomi,regulators", 1);
	if (!rail)
		return -ENODEV;
	val = i2c_smbus_read_byte_data(rail, WL_EN);
	if (val < 0) {
		put_device(&rail->dev);
		return val;
	}
	if (on)
		val |= BIT(1);
	else
		val &= ~BIT(1);
	rc = i2c_smbus_write_byte_data(rail, WL_EN, val);
	if (!rc && g_chopin_cam->receiver && g_chopin_cam->receiver->held &&
	    g_chopin_cam->receiver->held->sensor->wl) {
		if (on)
			g_chopin_cam->receiver->held->original_en |= BIT(1);
		else
			g_chopin_cam->receiver->held->original_en &= ~BIT(1);
	}
	put_device(&rail->dev);
	return rc;
}
EXPORT_SYMBOL_GPL(chopin_wl2866d2_dvdd2_set);

static void cam_remove(struct platform_device *pdev)
{
	struct cam *cam = platform_get_drvdata(pdev);

	scoped_guard(mutex, &g_chopin_cam_lock) {
		if (g_chopin_cam == cam)
			g_chopin_cam = NULL;
	}
	if (cam->pm_nb_registered) {
		unregister_pm_notifier(&cam->pm_nb);
		cam->pm_nb_registered = false;
	}
	if (cam->boot) {
		cancel_delayed_work_sync(&cam->boot->work);
		complete_all(&cam->boot->done);
	}
#ifdef CHOPIN_MDP_GCE
	if (cam->receiver && cam->receiver->link && cam->receiver->link->worker) {
		scoped_guard(mutex, &cam->lock)
			cam->suspend_preparing = true;
		flush_workqueue(cam->receiver->link->worker);
	}
#endif
	scoped_guard(mutex, &cam->lock) {
		struct receiver *r = cam->receiver;

		if (r && r->live && !cam->pm_suspended_live && !cam->fault) {
			r->armed = false;
			if (!isp_irq_close(r)) {
				if (!cam->fault && r->ccu && r->ccu->refs)
					ccu_detach(r->ccu);
				if (!cam->fault && r->images)
					image_stop(r->images);
				if (!cam->fault && r->raw)
					raw_session_stop(r->raw);
				r->live = false;
			}
		}
	}
}

static struct attribute *cam_attrs[] = {
	&dev_attr_identify.attr, &dev_attr_receiver.attr, &dev_attr_memory.attr,
	&dev_attr_raw.attr, &dev_attr_mdp_plan.attr, &dev_attr_mdp_input.attr, NULL
};
ATTRIBUTE_GROUPS(cam);

static int cam_pm_notify(struct notifier_block *nb, unsigned long event, void *unused);

static int cam_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct cam *cam;
	int i, rc;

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
	/* Keep isolated identity and non-DRM diagnostic profiles manual. */
	if (of_property_read_bool(of_root, "xiaomi,chopin-native-drm") &&
	    of_property_read_bool(dev->of_node, "xiaomi,k10a-camera-mdp")) {
		cam->boot = devm_kzalloc(dev, sizeof(*cam->boot), GFP_KERNEL);
		if (!cam->boot)
			return -ENOMEM;
		cam->boot->cam = cam;
		init_completion(&cam->boot->done);
		INIT_DELAYED_WORK(&cam->boot->work, cam_boot_work);
	}
	rc = receiver_register(cam);
	if (!rc) {
		scoped_guard(mutex, &g_chopin_cam_lock)
			g_chopin_cam = cam;
	}
	if (cam->boot) {
		if (rc || !cam->receiver->raw) {
			complete_all(&cam->boot->done);
		} else {
			cam->pm_nb.notifier_call = cam_pm_notify;
			if (!register_pm_notifier(&cam->pm_nb))
				cam->pm_nb_registered = true;
			cam->boot->deadline = jiffies + msecs_to_jiffies(30000);
			queue_delayed_work(system_freezable_wq, &cam->boot->work, 0);
		}
	}
	return rc;
}

static bool cam_dis_mtcmos_on(struct receiver *r)
{
	/* Verify DIS MTCMOS power status, SRAM/RST/ISO/CLK_DIS completion (0x0d),
	 * and DIS MM bus de-isolation (0x2d0 BIT(10) clear) before restoring camera.
	 */
	return r && r->spm && r->infra &&
	       (readl(r->spm + 0x16c) & BIT(20)) &&
	       (readl(r->spm + 0x170) & BIT(20)) &&
	       (readl(r->spm + 0x350) & 0x111f) == 0x0d &&
	       !(readl(r->infra + 0x2d0) & BIT(10));
}

/* A full DIS off/on cycle releases the shared RAW-B, IMG2 and IPE
 * protections during display bring-up. Accept exactly that observed
 * signature, with all child power domains still down. Never reassert
 * shared bits under live scanout, or discard unrelated protection.
 */
static int cam_resume_isolation(struct receiver *r)
{
	u32 mm, raw, img;
	int i;

	if (!domain_is(r, CAM_MAIN | CAM_RAW | IMAGE_DOMAINS, 0) ||
	    r->domain_owned || r->owned_raw || r->owned_img || !r->raw || !r->images)
		return -EBUSY;
	if ((readl(r->spm + CAM_POWER_REG) & 0x111f) != 0x1112)
		return -EAGAIN;
	for (i = 0; i < 3; i++) {
		if ((readl(r->raw->pipe[i].pwr) & 0x111f) != 0x1112 ||
		    (readl(r->images->unit[i].pwr) & 0x111f) != 0x1112)
			return -EAGAIN;
	}
	mm = readl(r->infra + 0x2d0);
	raw = mm & RAW_ISOLATE;
	img = mm & GENMASK(17, 14);
	if (raw == r->raw_isolation && img == (r->image_isolation[1] | r->image_isolation[2]))
		return 0;
	if (r->raw_isolation != RAW_ISOLATE || raw != (RAW_ISOLATE & ~GENMASK(21, 20)) ||
	    r->image_isolation[0] != 0x300 || r->image_isolation[1] != 0xc000 ||
	    r->image_isolation[2] != 0x30000 || img ||
	    (readl(r->infra + 0xdc8) & 0x300) != 0x300)
		return -EHOSTDOWN;
	WRITE_ONCE(r->raw_isolation, raw);
	WRITE_ONCE(r->image_isolation[1], 0);
	WRITE_ONCE(r->image_isolation[2], 0);
	dev_info(r->cam->dev, "camera resume: reconciled DIS shared protection MM=%x\n", mm);
	return 0;
}

static int cam_pm_restore_locked(struct cam *cam)
{
	struct receiver *r = cam->receiver;
	int rc;

	lockdep_assert_held(&cam->lock);
	if (cam->suspend_preparing)
		return -EAGAIN;
	if (cam->fault || !r)
		return -EIO;
	if (!cam->pm_suspended_live)
		return 0;
	if (!cam_dis_mtcmos_on(r))
		return -EAGAIN;
	rc = cam_resume_isolation(r);
	if (rc) {
		dev_warn_ratelimited(cam->dev, "camera resume: isolation mismatch %d MM=%x MM2=%x\n",
				     rc, readl(r->infra + 0x2d0), readl(r->infra + 0xdc8));
		return rc;
	}
	rc = raw_session_start(r->raw, false);
	if (!rc)
		rc = image_start(r->images, false);
	if (!rc)
		rc = ccu_attach(r->ccu, false);
	if (!rc)
		rc = isp_irq_open(r, false);
	if (rc) {
		dev_err(cam->dev, "camera resume restore failed: %d mdp=%u raw=%u image=%u MM=%x MM2=%x raw_iso=%x\n",
			rc, r->mdp->stage, r->raw->stage, r->images->stage,
			r->mdp->protection[1], r->mdp->protection[2], r->raw_isolation);
		if (!cam->fault && r->ccu->refs)
			ccu_detach(r->ccu);
		if (!cam->fault)
			image_stop(r->images);
		if (!cam->fault)
			raw_session_stop(r->raw);
		return rc;
	}
	WRITE_ONCE(cam->pm_suspended_live, false);
	r->armed = true;
	return 0;
}

/* VDEC/VENC share M4U page tables with the image and display paths.
 * After a real MDP power collapse the decode engine must not DMA until
 * the MDP supplier and both IOMMUs are live. Opening mtk_mdp to convert
 * the first decoded frame is already too late.
 */
int chopin_cam_prepare_codec(void);
int chopin_cam_prepare_codec(void)
{
	struct cam *cam;
	struct receiver *r;
	int ret;

	guard(mutex)(&g_chopin_cam_lock);
	cam = g_chopin_cam;
	if (!cam)
		return -ENODEV;
	guard(mutex)(&cam->lock);
	if (cam->fault)
		return -EIO;
	if (cam->suspend_preparing)
		return -EAGAIN;
	if (!cam->pm_suspended_live)
		return 0;
	ret = cam_pm_restore_locked(cam);
	if (ret)
		return ret;
	r = cam->receiver;
	if (!r->armed || !r->mdp->pm_on || !r->raw->display_sampled ||
	    !r->raw->shared_table || !r->raw->display_table) {
		/* A later open must not skip a failed post-restore check. */
		cam->fault = true;
		return -EHOSTDOWN;
	}
	dev_info(cam->dev, "codec: MDP and shared M4U tables restored before DMA\n");
	return 0;
}
EXPORT_SYMBOL_GPL(chopin_cam_prepare_codec);

static int cam_pm_notify(struct notifier_block *nb, unsigned long event, void *unused)
{
	struct cam *cam = container_of(nb, struct cam, pm_nb);
	struct receiver *r;
	int rc = 0;

	if (event == PM_SUSPEND_PREPARE) {
		scoped_guard(mutex, &cam->lock) {
			r = cam->receiver;
#ifdef CHOPIN_MDP_GCE
			if (r && r->link && r->link->worker) {
				struct mdp_discovery *m = r->discovery;

				/* Serialize admission first. Workers already accepted
				 * must finish before the mailbox's suspend callback.
				 * Completed mappings awaiting WAIT do not run DMA.
				 */
				cam->suspend_preparing = true;
				mutex_unlock(&cam->lock);
				flush_workqueue(r->link->worker);
				mutex_lock(&cam->lock);
				if (m->async_queued != m->async_done || m->stalled_job) {
					cam->suspend_preparing = false;
					return NOTIFY_BAD;
				}
			}
#endif
			/* A background wake can leave DIS and CAM off. Re-arm the
			 * gate even if there is no new shutdown work this cycle.
			 */
			if (cam->pm_suspended_live) {
				cam->suspend_preparing = true;
				return NOTIFY_DONE;
			}
			if (!r || !r->live || cam->fault ||
			    r->link->on || r->discovery->stalled_codec ||
			    r->discovery->users != r->discovery->media_users || r->ge_users ||
			    r->isp_users || r->held || r->sen_users || r->kd_users ||
			    r->cal_users ||
			    (r->dip && r->dip->users) ||
			    (r->rsc && r->rsc->users) ||
			    (r->mfb && r->mfb->users) ||
			    (r->af && r->af->users) ||
			    (r->provider && (r->provider->users || r->provider->running)) ||
			    (r->ccu && r->ccu->core && r->ccu->core->awake))
				return NOTIFY_DONE;
			rc = isp_irq_close(r);
			if (rc) {
				dev_err(cam->dev, "camera suspend aborted: isp_irq_close=%d\n", rc);
				cam->suspend_preparing = false;
				return NOTIFY_BAD;
			}
			r->armed = false;
			if (!cam->fault && r->ccu->refs)
				rc = ccu_detach(r->ccu) ?: rc;
			if (!cam->fault)
				rc = image_stop(r->images) ?: rc;
			if (!cam->fault)
				rc = raw_session_stop(r->raw) ?: rc;
			if (rc || cam->fault) {
				cam->fault = true;
				dev_err(cam->dev, "camera suspend teardown failed (%d), faulted\n", rc);
				cam->suspend_preparing = false;
				return NOTIFY_BAD;
			}
			cam->suspend_preparing = true;
			WRITE_ONCE(cam->pm_suspended_live, true);
			dev_info(cam->dev, "camera suspended: ISP/IPE/MDP/CAM MTCMOS & CCU off (0)\n");
		}
	} else if (event == PM_POST_SUSPEND) {
		scoped_guard(mutex, &cam->lock) {
			cam->suspend_preparing = false;
			/* If DIS MTCMOS is still off (background screen-off wake), stay suspended
			 * until DIS powers on or a camera open triggers lazy restore.
			 */
			if (cam->pm_suspended_live && cam_dis_mtcmos_on(cam->receiver))
				cam_pm_restore_locked(cam);
		}
	}
	return NOTIFY_DONE;
}

static const struct of_device_id cam_ids[] = {
	{ .compatible = "xiaomi,chopin-camera-id-v1" }, {}
};
MODULE_DEVICE_TABLE(of, cam_ids);
static struct platform_driver cam_driver = {
	.probe = cam_probe,
	.remove = cam_remove,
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
MODULE_DESCRIPTION("K10A native camera and ISP6s/CCU bring-up");
