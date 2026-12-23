// SPDX-License-Identifier: GPL-2.0-only
// NT36672C SPI for CSOT K10A. Protocol from Novatek's GPL nt36xxx driver
// (Xiaomi MT6893, drivers/input/touchscreen/NVT36672c). No flash operations.
#include <crypto/sha2.h>
#include <linux/compat.h>
#include <linux/firmware.h>
#include <linux/input/mt.h>
#include <linux/interrupt.h>
#include "chopin-touch-frame.h"
#include <linux/delay.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/mutex.h>
#include <linux/spi/spi.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

#define NVT_SRAM_CHUNK		128U

#define XMT_MODE_NUM		20
#define XMT_DOUBLETAP		14
#define NVT_DOUBLE_CLICK	15
#define NVT_DATA_PROTOCOL	30
#define NVT_PAGE_GESTURE	1
#define NVT_PAGE_PALM		4
#define NVT_PALM_ON		3
#define NVT_PALM_OFF		4
#define XMT_IOCTL_MAGIC		'T'
#define XMT_IOC_SET_CUR_VALUE	_IO(XMT_IOCTL_MAGIC, 0)
#define XMT_IOC_GET_CUR_VALUE	_IO(XMT_IOCTL_MAGIC, 1)
#define XMT_IOC_GET_DEF_VALUE	_IO(XMT_IOCTL_MAGIC, 2)
#define XMT_IOC_GET_MIN_VALUE	_IO(XMT_IOCTL_MAGIC, 3)
#define XMT_IOC_GET_MAX_VALUE	_IO(XMT_IOCTL_MAGIC, 4)
#define XMT_IOC_GET_MODE_VALUE	_IO(XMT_IOCTL_MAGIC, 5)
#define XMT_IOC_RESET_MODE	_IO(XMT_IOCTL_MAGIC, 6)
#define XMT_IOC_SET_LONG_VALUE	_IO(XMT_IOCTL_MAGIC, 7)

struct chopin_touch {
	struct spi_device *spi;
	struct input_dev *input;
	struct miscdevice xmt_misc;
	struct class *touch_class;
	struct device *touch_dev;
	bool palm_enabled;
	bool palm_active;
	bool gesture_armed;
	unsigned long gesture_settle_until;
	u8 wdt_err_cnt;
	u8 gesture_wdt_retries;
	struct work_struct gesture_recover_work;
	struct mutex lock;
	struct mutex pm_lock;
	struct workqueue_struct *pm_wq;
	struct work_struct resume_work;
	u8 *fw_buf;
	size_t fw_size;
	atomic_t startup_irqs;
	unsigned int transactions, transfer_errors;
	unsigned int suspends, resumes, resume_errors;
	u32 cur_page;
	int touch_mode[XMT_MODE_NUM];
	bool xmt_registered;
	bool ready;
	bool suspended;
	bool irq_disabled;
	u8 tx[132] __aligned(4);
	u8 rx[68] __aligned(4);
};

static DEFINE_MUTEX(g_chopin_ts_lock);
static struct chopin_touch *g_chopin_ts;

void chopin_touch_display_notify(bool on);
bool chopin_touch_gesture_enabled(void);

/* Both panel transitions must see the mode actually armed at suspend.
 * A HAL update while blank is a request for the next suspend.
 */
bool chopin_touch_gesture_enabled(void)
{
	guard(mutex)(&g_chopin_ts_lock);
	if (!g_chopin_ts)
		return false;
	guard(mutex)(&g_chopin_ts->pm_lock);
	guard(mutex)(&g_chopin_ts->lock);
	return g_chopin_ts->gesture_armed;
}
EXPORT_SYMBOL_GPL(chopin_touch_gesture_enabled);

static int nvt_page(struct chopin_touch *ts, u32 addr)
{
	u32 page = addr >> 7;
	int ret;

	if (ts->cur_page == page)
		return 0;
	ts->tx[0] = 0xff;
	ts->tx[1] = addr >> 15;
	ts->tx[2] = addr >> 7;
	ret = spi_write(ts->spi, ts->tx, 3);
	if (!ret)
		ts->cur_page = page;
	else
		ts->cur_page = U32_MAX;
	return ret;
}

static int nvt_read(struct chopin_touch *ts, u32 addr, u8 *out, size_t len)
{
	struct spi_transfer xfer = {
		.tx_buf = ts->tx, .rx_buf = ts->rx, .len = len + 2,
	};
	int ret;

	if (!len || len > sizeof(ts->rx) - 2)
		return -EINVAL;
	ret = nvt_page(ts, addr);
	if (ret)
		return ret;
	memset(ts->tx, 0, len + 2);
	ts->tx[0] = addr & 0x7f;
	ret = spi_sync_transfer(ts->spi, &xfer, 1);
	if (!ret)
		memcpy(out, ts->rx + 2, len);
	return ret;
}

#define NVT_FW "novatek_nt36672c_k10a_fw02.bin"
#define NVT_EVENT 0x22d00

static int nvt_write(struct chopin_touch *ts, u32 addr, const u8 *data, size_t len)
{
	int ret;

	if (!len || len > sizeof(ts->tx) - 1)
		return -EINVAL;
	ret = nvt_page(ts, addr);
	if (ret)
		return ret;
	ts->tx[0] = 0x80 | (addr & 0x7f);
	memcpy(ts->tx + 1, data, len);
	return spi_write(ts->spi, ts->tx, len + 1);
}

static int nvt_set(struct chopin_touch *ts, u32 addr, u8 value)
{
	return nvt_write(ts, addr, &value, 1);
}

static int nvt_reset(struct chopin_touch *ts)
{
	int ret = nvt_set(ts, 0x3f0fe, 0x69);

	ts->cur_page = U32_MAX;
	if (ret)
		return ret;
	msleep(6);
	return nvt_set(ts, 0x3f310, 0);
}

static int nvt_identify(struct chopin_touch *ts)
{
	struct device *dev = &ts->spi->dev;
	u8 id[6];
	int ret, i;

	ret = nvt_set(ts, 0x7fff80, 0x5a);
	if (ret)
		return ret;
	msleep(12);
	for (i = 0; i < 3; i++) {
		ret = nvt_reset(ts);
		if (!ret)
			ret = nvt_read(ts, 0x3f004, id, sizeof(id));
		if (ret)
			return ret;
		dev_info(dev, "chopin-ts trim=%02x:%02x%02x%02x\n",
			 id[0], id[3], id[4], id[5]);
		if ((id[0] == 0x0c || id[0] == 0x0d || id[0] == 0x0e || id[0] == 0x20) &&
		    id[3] == 0x72 && id[4] == 0x66 && id[5] == 0x03)
			return 0;
		msleep(30);
	}
	return -ENODEV;
}

/* Only the five nonempty sections of the pinned FW02. Reject other layouts
 * by digest first. No external address, size or transfer command interface.
 */
static const struct nvt_region {
	u32 src, dst, bytes;
} regions[] = {
	{ 0x00100, 0x00000, 0x124ec }, /* ILM */
	{ 0x180d0, 0x27110, 0x044f8 }, /* DLM */
	{ 0x00000, 0x27010, 0x00100 }, /* header */
	{ 0x125ec, 0x124ec, 0x00ade },
	{ 0x130ca, 0x20000, 0x008e6 },
};

static int nvt_sram(struct chopin_touch *ts, const u8 *fw_data, size_t fw_size)
{
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(regions); i++) {
		const struct nvt_region *r = &regions[i];
		u32 off = 0;

		if (r->src + r->bytes > fw_size || r->dst + r->bytes > 0x2c000)
			return -EINVAL;
		while (off < r->bytes) {
			u32 addr = r->dst + off;
			u32 n = min3(128U - (addr & 127), r->bytes - off, NVT_SRAM_CHUNK);

			ret = nvt_write(ts, addr, fw_data + r->src + off, n);
			if (ret)
				return ret;
			off += n;
		}
		cond_resched();
	}
	return 0;
}

static int nvt_crc_report(struct chopin_touch *ts, const u8 *fw_data, bool verbose)
{
	u8 flags, golden[8], actual[8];
	bool golden_ok, ilm_ok, dlm_ok;
	int ret;

	ret = nvt_read(ts, 0x3f133, &flags, 1);
	if (!ret)
		ret = nvt_read(ts, 0x3f100, golden, sizeof(golden));
	if (!ret)
		ret = nvt_read(ts, 0x3f120, actual, sizeof(actual));
	if (ret)
		return ret;
	golden_ok = !memcmp(golden, fw_data + 24, 8);
	ilm_ok = !memcmp(actual, fw_data + 24, 4);
	dlm_ok = !memcmp(actual + 4, fw_data + 28, 4);
	if (verbose || !ilm_ok)
		dev_info(&ts->spi->dev, "chopin-ts CRC flags=%02x golden=%d ilm=%d dlm=%d\n",
			 flags, golden_ok, ilm_ok, dlm_ok);
	return ilm_ok ? 0 : -EBADMSG;
}

static int nvt_start(struct chopin_touch *ts, const u8 *fw_data, size_t fw_size, bool verbose)
{
	u8 value = 0, info[8];
	int i, ret;

	ret = nvt_reset(ts);
	if (!ret)
		ret = nvt_sram(ts, fw_data, fw_size);
	if (ret)
		return ret;
	/* Hardware CRC v2 uses little endian address and length minus one. */
	for (i = 0; i < 2; i++) {
		const u8 *h = fw_data + 12 * i;

		ret = nvt_write(ts, 0x3f128 + 4 * i, h + 4, 3);
		if (!ret)
			ret = nvt_write(ts, i ? 0x3f130 : 0x3f118, h + 8, 3);
		if (!ret)
			ret = nvt_write(ts, 0x3f100 + 4 * i, fw_data + 24 + i * 4, 4);
		if (ret)
			return ret;
	}
	ret = nvt_read(ts, 0x3f30e, &value, 1);
	if (!ret)
		ret = nvt_set(ts, 0x3f30e, value | BIT(7));
	if (!ret)
		ret = nvt_set(ts, NVT_EVENT + 0x60, 0);
	if (!ret)
		ret = nvt_set(ts, NVT_EVENT + 0x50, 0xae);
	if (!ret)
		ret = nvt_set(ts, 0x3f10d, 1);
	if (ret)
		return ret;
	for (i = 0; i < 60; i++) {
		msleep(10);
		ret = nvt_read(ts, NVT_EVENT + 0x60, &value, 1);
		if (ret)
			return ret;
		if (verbose && (i == 0 || i == 10 || i == 59))
			dev_info(&ts->spi->dev, "chopin-ts reset[%d]=%02x\n", i, value);
		if (value >= 0xa1 && value <= 0xaf)
			break;
	}
	ret = nvt_crc_report(ts, fw_data, verbose);
	if (ret)
		return ret;
	ret = nvt_read(ts, NVT_EVENT + 0x78, info, sizeof(info));
	if (ret)
		return ret;
	if (verbose)
		dev_info(&ts->spi->dev, "chopin-ts state=%02x fw=%02x/%02x grid=%ux%u\n",
			 value, info[0], info[1], info[2], info[3]);
	if (value < 0xa1 || value > 0xaf)
		return -ETIMEDOUT;
	return info[0] == 11 && info[1] == 244 && info[2] == 16 && info[3] == 36 ?
	       0 : -EBADMSG;
}

static void chopin_ts_release_touches(struct chopin_touch *ts);

static void nvt_palm_event(struct chopin_touch *ts, bool active)
{
	lockdep_assert_held(&ts->lock);
	if (ts->palm_active == active)
		return;
	ts->palm_active = active;
	if (active)
		chopin_ts_release_touches(ts);
	if (ts->touch_dev)
		sysfs_notify(&ts->touch_dev->kobj, NULL, "palm_sensor");
}

static int nvt_palm_switch(struct chopin_touch *ts, bool enable)
{
	lockdep_assert_held(&ts->lock);
	msleep(35);
	return nvt_set(ts, NVT_EVENT + 0x50, enable ? 0x73 : 0x74);
}

static bool nvt_double_click(const u8 *frame)
{
	u8 id = frame[0] >> 3, sum = 0;
	int i;

	/* nvt_read strips the SPI header. Stock point_data[1] is frame[0]. */
	if (id == NVT_DATA_PROTOCOL && frame[1] == NVT_PAGE_GESTURE)
		id = frame[2];
	if (id != NVT_DOUBLE_CLICK)
		return false;
	for (i = 0; i < NVT_BYTES; i++)
		sum += frame[i];
	return !sum;
}

/* The threaded IRQ only takes lock. PM takes pm_lock then lock and
 * never waits for an IRQ while holding lock.
 */
static void chopin_ts_mask_irq(struct chopin_touch *ts)
{
	lockdep_assert_held(&ts->lock);
	smp_store_release(&ts->ready, false);
	if (ts->gesture_armed) {
		disable_irq_wake(ts->spi->irq);
		ts->gesture_armed = false;
	}
	if (!ts->irq_disabled) {
		disable_irq_nosync(ts->spi->irq);
		ts->irq_disabled = true;
	}
}

static void chopin_ts_unmask_irq(struct chopin_touch *ts)
{
	lockdep_assert_held(&ts->lock);
	smp_store_release(&ts->ready, true);
	if (ts->irq_disabled) {
		ts->irq_disabled = false;
		enable_irq(ts->spi->irq);
	}
}

static irqreturn_t nvt_irq(int irq, void *data)
{
	struct chopin_touch *ts = data;
	struct input_dev *input;
	struct nvt_slot slots[NVT_SLOTS];
	u8 frame[NVT_BYTES];
	int i, active, ret;

	if (!smp_load_acquire(&ts->ready)) {
		atomic_inc(&ts->startup_irqs);
		return IRQ_HANDLED;
	}
	input = ts->input;
	guard(mutex)(&ts->lock);
	if (!smp_load_acquire(&ts->ready))
		return IRQ_HANDLED;
	ret = nvt_read(ts, NVT_EVENT, frame, sizeof(frame));
	ts->transactions++;
	if (ret) {
		ts->transfer_errors++;
		ts->wdt_err_cnt = 0;
		return IRQ_HANDLED;
	}
	if ((frame[0] == 0xfe || frame[0] == 0xfd) && !memchr_inv(frame, frame[0], 6)) {
		if (ts->gesture_armed && time_before(jiffies, ts->gesture_settle_until))
			return IRQ_HANDLED;
		if (++ts->wdt_err_cnt < 10)
			return IRQ_HANDLED;
		ts->wdt_err_cnt = 0;
		if (ts->gesture_armed) {
			if (ts->gesture_wdt_retries < 2) {
				ts->gesture_wdt_retries++;
				dev_warn(&ts->spi->dev,
					 "gesture watchdog (%02x %02x %02x %02x), reloading LPWG (%u/2)\n",
					 frame[0], frame[1], frame[2], frame[3],
					 ts->gesture_wdt_retries);
				if (!ts->irq_disabled) {
					disable_irq_nosync(ts->spi->irq);
					ts->irq_disabled = true;
				}
				queue_work(ts->pm_wq, &ts->gesture_recover_work);
			} else {
				dev_warn(&ts->spi->dev,
					 "gesture watchdog storm (%02x %02x), disabling wake until resume\n",
					 frame[0], frame[1]);
				chopin_ts_mask_irq(ts);
			}
		} else if (!ts->suspended) {
			dev_warn_ratelimited(&ts->spi->dev, "touch watchdog reset, reloading firmware\n");
			chopin_ts_mask_irq(ts);
			queue_work(ts->pm_wq, &ts->resume_work);
		}
		return IRQ_HANDLED;
	}
	ts->wdt_err_cnt = 0;
	if (!memchr_inv(frame, 0x77, 6))
		return IRQ_HANDLED;
	if (ts->gesture_armed) {
		if (nvt_double_click(frame)) {
			pm_wakeup_event(&ts->spi->dev, 5000);
			input_report_key(input, KEY_WAKEUP, 1);
			input_sync(input);
			input_report_key(input, KEY_WAKEUP, 0);
			input_sync(input);
		}
		return IRQ_HANDLED;
	}
	/* Stock palm packets precede the point-data checksum check. */
	if ((frame[0] >> 3) == NVT_DATA_PROTOCOL && frame[1] == NVT_PAGE_PALM) {
		if (ts->palm_enabled && (frame[2] == NVT_PALM_ON || frame[2] == NVT_PALM_OFF))
			nvt_palm_event(ts, frame[2] == NVT_PALM_ON);
		return IRQ_HANDLED;
	}
	if (ts->palm_active)
		return IRQ_HANDLED;
	active = nvt_decode(frame, slots);
	if (active < 0)
		return IRQ_HANDLED;
	for (i = 0; i < NVT_SLOTS; i++) {
		if (!(active & BIT(i)))
			continue;
		input_mt_slot(input, i);
		input_mt_report_slot_state(input, MT_TOOL_FINGER, true);
		input_report_abs(input, ABS_MT_POSITION_X, slots[i].x);
		input_report_abs(input, ABS_MT_POSITION_Y, slots[i].y);
		input_report_abs(input, ABS_MT_TOUCH_MAJOR, slots[i].width);
		input_report_abs(input, ABS_MT_PRESSURE, slots[i].pressure);
	}
	input_mt_sync_frame(input);
	input_sync(input);
	return IRQ_HANDLED;
}

/* Only the firmware reset state. No touch frames or arbitrary addresses. */
static ssize_t reset_state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_touch *ts = dev_get_drvdata(dev);
	u8 state;
	int ret;

	mutex_lock(&ts->lock);
	if (!smp_load_acquire(&ts->ready) || ts->suspended) {
		mutex_unlock(&ts->lock);
		return -EBUSY;
	}
	ret = nvt_read(ts, NVT_EVENT + 0x60, &state, 1);
	ts->transactions++;
	if (ret)
		ts->transfer_errors++;
	mutex_unlock(&ts->lock);
	if (ret)
		return ret;
	return sysfs_emit(buf, "%02x\n", state);
}
static DEVICE_ATTR_RO(reset_state);

static ssize_t bus_stats_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_touch *ts = dev_get_drvdata(dev);

	guard(mutex)(&ts->lock);
	return sysfs_emit(buf, "reads=%u errors=%u suspended=%u suspends=%u resumes=%u resume_errors=%u\n",
			  ts->transactions, ts->transfer_errors, ts->suspended,
			  ts->suspends, ts->resumes, ts->resume_errors);
}
static DEVICE_ATTR_RO(bus_stats);

static struct attribute *chopin_ts_attrs[] = {
	&dev_attr_reset_state.attr, &dev_attr_bus_stats.attr, NULL
};
ATTRIBUTE_GROUPS(chopin_ts);

static atomic_t chopin_dt2w_enabled = ATOMIC_INIT(0);

bool chopin_touch_doubleclick_enabled(void);
bool chopin_touch_doubleclick_enabled(void)
{
	return atomic_read(&chopin_dt2w_enabled) != 0;
}
EXPORT_SYMBOL_GPL(chopin_touch_doubleclick_enabled);

static ssize_t double_tap_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_touch *ts = dev_get_drvdata(dev);

	guard(mutex)(&ts->lock);
	return sysfs_emit(buf, "%d\n", ts->touch_mode[XMT_DOUBLETAP]);
}

static ssize_t double_tap_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct chopin_touch *ts = dev_get_drvdata(dev);
	bool enable;

	if (kstrtobool(buf, &enable))
		return -EINVAL;
	guard(mutex)(&ts->lock);
	ts->touch_mode[XMT_DOUBLETAP] = enable;
	atomic_set(&chopin_dt2w_enabled, enable ? 1 : 0);
	return count;
}
static DEVICE_ATTR_RW(double_tap);

static ssize_t palm_sensor_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_touch *ts = dev_get_drvdata(dev);

	guard(mutex)(&ts->lock);
	return sysfs_emit(buf, "%d\n", ts->palm_active);
}

static ssize_t palm_sensor_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct chopin_touch *ts = dev_get_drvdata(dev);
	bool enable;
	int ret;

	if (kstrtobool(buf, &enable))
		return -EINVAL;
	guard(mutex)(&ts->lock);
	if (smp_load_acquire(&ts->ready) && !ts->suspended) {
		ret = nvt_palm_switch(ts, enable);
		if (ret)
			return ret;
	}
	ts->palm_enabled = enable;
	if (!enable)
		nvt_palm_event(ts, false);
	return count;
}
static DEVICE_ATTR(palm_sensor, 0664, palm_sensor_show, palm_sensor_store);

static struct attribute *touch_attrs[] = {
	&dev_attr_double_tap.attr, &dev_attr_palm_sensor.attr, NULL
};
ATTRIBUTE_GROUPS(touch);

static long xmt_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct chopin_touch *ts;
	int __user *ubuf = (int __user *)arg;
	int buf[6] = {};
	int mode, ret = 0;
	bool stock = _IOC_TYPE(cmd) == 't';

	/* PixelOS power-mode.cpp passes exactly {touch_id, mode, value}.
	 * Keep the earlier two-word uppercase interface for local clients.
	 */
	if (!stock && _IOC_TYPE(cmd) != XMT_IOCTL_MAGIC)
		return -ENOTTY;
	if (copy_from_user(buf, ubuf, (stock ? 3 : 2) * sizeof(int)))
		return -EFAULT;
	if (stock) {
		if (buf[0] != 0)
			return -EINVAL;
		cmd = _IO(XMT_IOCTL_MAGIC, _IOC_NR(cmd));
		buf[0] = buf[1];
		buf[1] = buf[2];
		/* Xiaomi reserves mode 11 for AOD. Legacy clients use it for RF. */
		if (buf[0] == 11)
			return -EOPNOTSUPP;
		if (buf[0] == 12)
			buf[0] = 11;
	}
	guard(mutex)(&g_chopin_ts_lock);
	ts = g_chopin_ts;
	if (!ts || &ts->xmt_misc != file->private_data)
		return -ENODEV;
	mode = buf[0];
	if (mode < 0 || mode >= XMT_MODE_NUM)
		return -EINVAL;
	guard(mutex)(&ts->lock);
	switch (cmd) {
	case XMT_IOC_SET_CUR_VALUE:
	case XMT_IOC_SET_LONG_VALUE: {
		u8 fw_cmd[2] = {};
		bool send = true;

		if (mode == XMT_DOUBLETAP && (cmd != XMT_IOC_SET_CUR_VALUE ||
					      buf[1] < 0 || buf[1] > 1))
			return -EINVAL;
		ts->touch_mode[mode] = buf[1];
		if (mode == XMT_DOUBLETAP)
			atomic_set(&chopin_dt2w_enabled, buf[1] ? 1 : 0);
		/* Forward real NT36672C firmware commands matching stock 4.14 nt36xxx.c. */
		switch (mode) {
		case 2: /* Touch_UP_THRESHOLD (stock max 2) */
			fw_cmd[0] = 0x71;
			fw_cmd[1] = clamp_t(int, buf[1], 0, 2);
			break;
		case 3: /* Touch_Tolerance (stock max 2) */
			fw_cmd[0] = 0x70;
			fw_cmd[1] = clamp_t(int, buf[1], 0, 2);
			break;
		case 7: /* Touch_Edge_Filter (stock max 3, default 2) */
			fw_cmd[0] = 0x72;
			fw_cmd[1] = clamp_t(int, buf[1], 0, 3);
			break;
		case 8: /* Touch_Panel_Orientation */
			fw_cmd[0] = buf[1] == 1 ? 0xbc : buf[1] == 3 ? 0xbb : 0xba;
			break;
		case 11: /* Touch_Resist_RF */
			fw_cmd[0] = buf[1] ? 0x75 : 0x76;
			break;
		default:
			send = false;
			break;
		}
		if (send && !ts->suspended && smp_load_acquire(&ts->ready)) {
			ret = nvt_write(ts, NVT_EVENT + 0x50, fw_cmd, sizeof(fw_cmd));
			nvt_page(ts, NVT_EVENT);
		}
		break;
	}
	case XMT_IOC_RESET_MODE: {
		u8 fw_cmd[2] = {};
		int def_val = (mode == 7) ? 2 : 0;

		ts->touch_mode[mode] = def_val;
		if (mode == XMT_DOUBLETAP)
			atomic_set(&chopin_dt2w_enabled, 0);
		if (!ts->suspended && smp_load_acquire(&ts->ready)) {
			if (mode == 2) { fw_cmd[0] = 0x71; fw_cmd[1] = 0; }
			else if (mode == 3) { fw_cmd[0] = 0x70; fw_cmd[1] = 0; }
			else if (mode == 7) { fw_cmd[0] = 0x72; fw_cmd[1] = 2; }
			else if (mode == 8) { fw_cmd[0] = 0xba; }
			else if (mode == 11) { fw_cmd[0] = 0x76; }
			if (fw_cmd[0]) {
				ret = nvt_write(ts, NVT_EVENT + 0x50, fw_cmd, sizeof(fw_cmd));
				nvt_page(ts, NVT_EVENT);
			}
		}
		break;
	}
	case XMT_IOC_GET_CUR_VALUE:
		buf[0] = ts->touch_mode[mode];
		ret = copy_to_user(ubuf, buf, sizeof(int)) ? -EFAULT : 0;
		break;
	case XMT_IOC_GET_DEF_VALUE:
		buf[0] = (mode == 7) ? 2 : 0;
		ret = copy_to_user(ubuf, buf, sizeof(int)) ? -EFAULT : 0;
		break;
	case XMT_IOC_GET_MIN_VALUE:
		buf[0] = 0;
		ret = copy_to_user(ubuf, buf, sizeof(int)) ? -EFAULT : 0;
		break;
	case XMT_IOC_GET_MAX_VALUE:
		buf[0] = (mode == 2 || mode == 3) ? 2 :
			 (mode == 7 || mode == 8) ? 3 : (mode == 9 ? 240 : 1);
		ret = copy_to_user(ubuf, buf, sizeof(int)) ? -EFAULT : 0;
		break;
	case XMT_IOC_GET_MODE_VALUE:
		buf[0] = ts->touch_mode[mode];
		buf[1] = (mode == 7) ? 2 : 0;
		buf[2] = 0;
		buf[3] = (mode == 2 || mode == 3) ? 2 :
			 (mode == 7 || mode == 8) ? 3 : (mode == 9 ? 240 : 1);
		ret = copy_to_user(ubuf, buf, 4 * sizeof(int)) ? -EFAULT : 0;
		break;
	default:
		return -ENOTTY;
	}
	if (stock && (cmd == XMT_IOC_SET_CUR_VALUE || cmd == XMT_IOC_RESET_MODE))
		return put_user(0, ubuf);
	return ret;
}

static const struct file_operations xmt_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = xmt_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static void chopin_ts_apply_modes_locked(struct chopin_touch *ts)
{
	static const int modes[] = { 2, 3, 7, 8, 11 };
	int i;

	for (i = 0; i < ARRAY_SIZE(modes); i++) {
		int mode = modes[i];
		int val = ts->touch_mode[mode];
		u8 fw_cmd[2] = {};

		if (!val)
			continue;
		switch (mode) {
		case 2:
			fw_cmd[0] = 0x71;
			fw_cmd[1] = clamp_t(int, val, 0, 4);
			break;
		case 3:
			fw_cmd[0] = 0x70;
			fw_cmd[1] = clamp_t(int, val, 0, 4);
			break;
		case 7:
			fw_cmd[0] = 0x72;
			fw_cmd[1] = clamp_t(int, val, 0, 3);
			break;
		case 8:
			fw_cmd[0] = val == 1 ? 0xbc : val == 3 ? 0xbb : 0xba;
			break;
		case 11:
			fw_cmd[0] = 0x75;
			break;
		}
		nvt_write(ts, NVT_EVENT + 0x50, fw_cmd, sizeof(fw_cmd));
	}
	nvt_page(ts, NVT_EVENT);
}

static void chopin_ts_release_touches(struct chopin_touch *ts)
{
	int i;

	for (i = 0; i < NVT_SLOTS; i++) {
		input_mt_slot(ts->input, i);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
	}
	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
}

static void chopin_ts_suspend_sync(struct chopin_touch *ts)
{
	int ret;

	/* Block IRQ-queued recovery until this transition is complete. */
	disable_work_sync(&ts->resume_work);
	disable_work_sync(&ts->gesture_recover_work);
	mutex_lock(&ts->pm_lock);
	if (ts->suspended)
		goto out;
	mutex_lock(&ts->lock);
	chopin_ts_mask_irq(ts);
	ts->wdt_err_cnt = 0;
	ts->gesture_wdt_retries = 0;
	mutex_unlock(&ts->lock);
	synchronize_irq(ts->spi->irq);
	mutex_lock(&ts->lock);
	if (ts->palm_enabled) {
		nvt_palm_event(ts, false);
		if (nvt_palm_switch(ts, false))
			dev_warn(&ts->spi->dev, "palm suspend failed\n");
	}
	msleep(10);
	ts->cur_page = U32_MAX;
	if (ts->touch_mode[XMT_DOUBLETAP] && device_may_wakeup(&ts->spi->dev)) {
		u8 st_before = 0, cmd_after = 0, st_after = 0;

		nvt_read(ts, NVT_EVENT + 0x60, &st_before, 1);
		ret = nvt_set(ts, NVT_EVENT + 0x50, 0x13);
		if (!ret)
			ret = enable_irq_wake(ts->spi->irq);
		if (!ret) {
			ts->gesture_armed = true;
			ts->gesture_settle_until = jiffies + msecs_to_jiffies(600);
			msleep(10);
			nvt_read(ts, NVT_EVENT + 0x50, &cmd_after, 1);
			nvt_read(ts, NVT_EVENT + 0x60, &st_after, 1);
			dev_info(&ts->spi->dev, "LPWG armed: st=%02x->%02x cmd=%02x\n",
				 st_before, st_after, cmd_after);
		} else {
			dev_warn(&ts->spi->dev, "gesture arm failed: %d, using deep sleep\n", ret);
			msleep(10);
			ts->cur_page = U32_MAX;
		}
	}
	if (!ts->gesture_armed)
		nvt_set(ts, NVT_EVENT + 0x50, 0x11);
	msleep(10);
	/* The first gesture read must not reselect the event page. */
	ts->cur_page = ts->gesture_armed ? NVT_EVENT >> 7 : U32_MAX;
	chopin_ts_release_touches(ts);
	ts->suspended = true;
	ts->suspends++;
	mutex_unlock(&ts->lock);
	/* Finish LPWG entry before IRQ traffic or panel Sleep-In. */
	msleep(50);
	mutex_lock(&ts->lock);
	if (ts->gesture_armed)
		chopin_ts_unmask_irq(ts);
	mutex_unlock(&ts->lock);
out:
	mutex_unlock(&ts->pm_lock);
	enable_work(&ts->gesture_recover_work);
	enable_work(&ts->resume_work);
}

static void chopin_ts_gesture_recover_work(struct work_struct *work)
{
	struct chopin_touch *ts = container_of(work, struct chopin_touch, gesture_recover_work);
	int ret;

	mutex_lock(&ts->pm_lock);
	if (!ts->suspended || !ts->gesture_armed || !ts->fw_buf) {
		mutex_unlock(&ts->pm_lock);
		return;
	}
	mutex_lock(&ts->lock);
	ts->wdt_err_cnt = 0;
	ts->cur_page = U32_MAX;
	ret = nvt_start(ts, ts->fw_buf, ts->fw_size, false);
	if (!ret) {
		msleep(10);
		ts->cur_page = U32_MAX;
		ret = nvt_set(ts, NVT_EVENT + 0x50, 0x13);
	}
	if (!ret) {
		msleep(50);
		ts->cur_page = NVT_EVENT >> 7;
		ts->gesture_settle_until = jiffies + msecs_to_jiffies(600);
		chopin_ts_unmask_irq(ts);
		dev_info(&ts->spi->dev, "gesture LPWG recovered cleanly\n");
	} else {
		dev_warn(&ts->spi->dev, "gesture LPWG reload failed: %d, disabling wake until resume\n", ret);
		chopin_ts_mask_irq(ts);
	}
	mutex_unlock(&ts->lock);
	mutex_unlock(&ts->pm_lock);
}

static void chopin_ts_resume_work(struct work_struct *work)
{
	struct chopin_touch *ts = container_of(work, struct chopin_touch, resume_work);
	u8 state = 0, pid[2], frame[NVT_BYTES];
	int attempt, ret = -EIO;

	mutex_lock(&ts->pm_lock);
	if (!ts->fw_buf) {
		mutex_unlock(&ts->pm_lock);
		return;
	}
	mutex_lock(&ts->lock);
	ts->wdt_err_cnt = 0;
	/* A masked IRQ while awake means WDT recovery or a failed reload.
	 * Always reload in that case, even if the reset byte looks valid.
	 */
	if (!ts->suspended && !ts->irq_disabled) {
		/* Self-heal if panel reset wiped SRAM without an early suspend. */
		ret = nvt_read(ts, NVT_EVENT + 0x60, &state, 1);
		if (!ret && state >= 0xa1 && state <= 0xaf) {
			mutex_unlock(&ts->lock);
			mutex_unlock(&ts->pm_lock);
			return;
		}
	}
	chopin_ts_mask_irq(ts);
	mutex_unlock(&ts->lock);
	synchronize_irq(ts->spi->irq);
	mutex_lock(&ts->lock);
	ts->cur_page = U32_MAX;
	for (attempt = 0; attempt < 3; attempt++) {
		if (attempt > 0) {
			nvt_set(ts, 0x7fff80, 0x5a);
			msleep(10);
		}
		ret = nvt_start(ts, ts->fw_buf, ts->fw_size, attempt > 0);
		if (!ret)
			break;
		dev_warn(&ts->spi->dev, "chopin-ts resume reload attempt %d failed: %d\n",
			 attempt + 1, ret);
		msleep(20);
	}
	if (!ret) {
		nvt_read(ts, NVT_EVENT + 0x9a, pid, sizeof(pid));
		nvt_read(ts, NVT_EVENT, frame, sizeof(frame));
		nvt_read(ts, NVT_EVENT + 0x60, &state, 1);
		chopin_ts_apply_modes_locked(ts);
		if (ts->palm_enabled && nvt_palm_switch(ts, true))
			dev_warn(&ts->spi->dev, "palm restore failed\n");
		ts->suspended = false;
		ts->resumes++;
		chopin_ts_unmask_irq(ts);
	} else {
		ts->resume_errors++;
	}
	mutex_unlock(&ts->lock);

	if (!ret) {
		dev_info(&ts->spi->dev, "chopin-ts resumed count=%u state=%02x\n",
			 ts->resumes, state);
	} else {
		dev_err(&ts->spi->dev, "chopin-ts resume failed after 3 attempts: %d\n", ret);
	}
	mutex_unlock(&ts->pm_lock);
}

extern void chopin_thermal_display_notify(bool on);

void chopin_touch_display_notify(bool on)
{
	struct chopin_touch *ts;
	void (*notify)(bool) = symbol_get(chopin_thermal_display_notify);

	if (notify) {
		notify(on);
		symbol_put(chopin_thermal_display_notify);
	}

	mutex_lock(&g_chopin_ts_lock);
	ts = g_chopin_ts;
	if (!ts) {
		mutex_unlock(&g_chopin_ts_lock);
		return;
	}
	if (on) {
		cancel_work(&ts->gesture_recover_work);
		queue_work(ts->pm_wq, &ts->resume_work);
	} else {
		chopin_ts_suspend_sync(ts);
	}
	mutex_unlock(&g_chopin_ts_lock);
}
EXPORT_SYMBOL_GPL(chopin_touch_display_notify);

static void chopin_ts_cleanup(void *data)
{
	struct chopin_touch *ts = data;

	mutex_lock(&g_chopin_ts_lock);
	if (g_chopin_ts == ts)
		g_chopin_ts = NULL;
	mutex_unlock(&g_chopin_ts_lock);
	disable_work_sync(&ts->resume_work);
	disable_work_sync(&ts->gesture_recover_work);
	mutex_lock(&ts->lock);
	chopin_ts_mask_irq(ts);
	mutex_unlock(&ts->lock);
	synchronize_irq(ts->spi->irq);
	destroy_workqueue(ts->pm_wq);
	ts->pm_wq = NULL;
	device_init_wakeup(&ts->spi->dev, false);
	if (ts->touch_dev)
		device_unregister(ts->touch_dev);
	if (ts->touch_class)
		class_destroy(ts->touch_class);
}

static void xmt_unregister(void *data)
{
	struct chopin_touch *ts = data;

	if (ts->xmt_registered) {
		misc_deregister(&ts->xmt_misc);
		ts->xmt_registered = false;
	}
}

static int chopin_ts_probe(struct spi_device *spi)
{
	static const u8 hash[SHA256_DIGEST_SIZE] = {
		0x11, 0x04, 0x54, 0xa1, 0xba, 0xdf, 0xb7, 0xac,
		0x2e, 0x43, 0x45, 0x94, 0x46, 0x5f, 0xdb, 0xc8,
		0x03, 0x42, 0x20, 0x0e, 0x59, 0x58, 0x0a, 0xab,
		0xf2, 0xfb, 0x4f, 0xaa, 0xcf, 0x2b, 0xfd, 0xff,
	};
	struct device *dev = &spi->dev;
	const struct firmware *fw;
	struct chopin_touch *ts;
	struct input_dev *input;
	u8 digest[SHA256_DIGEST_SIZE];
	const char *args;
	int ret;

	if (!of_property_read_bool(spi->controller->dev.of_node, "xiaomi,chopin-touch-spi") ||
	    of_property_read_string(of_chosen, "bootargs", &args) ||
	    !strstr(args, "panel_name=dsi_k10a_42_02_0b_dsc_vdo") ||
	    !strstr(args, "mtk_drm.panel_opt=0x53,0x42,") || spi->irq <= 0)
		return dev_err_probe(dev, -ENODEV, "chopin-ts panel or IRQ mismatch\n");
	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;
	ts->spi = spi;
	ts->cur_page = U32_MAX;
	mutex_init(&ts->lock);
	mutex_init(&ts->pm_lock);
	INIT_WORK(&ts->resume_work, chopin_ts_resume_work);
	INIT_WORK(&ts->gesture_recover_work, chopin_ts_gesture_recover_work);
	spi_set_drvdata(spi, ts);
	ret = request_firmware_direct(&fw, NVT_FW, dev);
	if (ret)
		return dev_err_probe(dev, ret, "chopin-ts missing private ramdisk firmware\n");
	sha256(fw->data, fw->size, digest);
	if (fw->size != 139264 || memcmp(hash, digest, sizeof(hash))) {
		release_firmware(fw);
		return dev_err_probe(dev, -EBADMSG, "chopin-ts unexpected firmware\n");
	}
	ts->fw_buf = devm_kmemdup(dev, fw->data, fw->size, GFP_KERNEL);
	if (!ts->fw_buf) {
		release_firmware(fw);
		return -ENOMEM;
	}
	ts->fw_size = fw->size;
	ret = nvt_identify(ts);
	if (ret) {
		release_firmware(fw);
		return dev_err_probe(dev, ret, "chopin-ts identify failed\n");
	}
	input = devm_input_allocate_device(dev);
	if (!input) {
		ret = -ENOMEM;
		goto release;
	}
	ts->input = input;
	input->name = "NVTCapacitiveTouchScreen";
	input->id.bustype = BUS_SPI;
	input_set_capability(input, EV_KEY, KEY_WAKEUP);
	input_set_abs_params(input, ABS_MT_POSITION_X, 0, 1079, 0, 0);
	input_set_abs_params(input, ABS_MT_POSITION_Y, 0, 2399, 0, 0);
	input_set_abs_params(input, ABS_MT_PRESSURE, 0, 1000, 0, 0);
	input_set_abs_params(input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	ret = input_mt_init_slots(input, NVT_SLOTS, INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (ret)
		goto release;
	ret = input_register_device(input);
	if (ret)
		goto release;
	ret = devm_request_threaded_irq(dev, spi->irq, NULL, nvt_irq,
					IRQF_ONESHOT | IRQF_TRIGGER_RISING, "chopin-ts", ts);
	if (!ret)
		ret = nvt_start(ts, ts->fw_buf, ts->fw_size, true);
	if (!ret) {
		u8 pid[2], frame[NVT_BYTES], state;
		struct nvt_slot slots[NVT_SLOTS];

		/* Restore the event page as the vendor driver does after PID.
		 * Drain one frame in case the boot edge preceded IRQ service.
		 * Never log contact identifiers, positions or raw packets.
		 */
		ret = nvt_read(ts, NVT_EVENT + 0x9a, pid, sizeof(pid));
		if (!ret)
			ret = nvt_read(ts, NVT_EVENT, frame, sizeof(frame));
		if (!ret) {
			msleep(120);
			ret = nvt_read(ts, NVT_EVENT + 0x60, &state, 1);
		}
		if (!ret)
			dev_info(dev, "chopin-ts early=%d pid_ok=%d valid=%d blank=%d state=%02x\n",
				 atomic_read(&ts->startup_irqs), pid[0] == 0x52 && pid[1] == 0x59,
				 nvt_decode(frame, slots) >= 0, !memchr_inv(frame, 0, sizeof(frame)),
				 state);
	}
release:
	release_firmware(fw);
	if (ret)
		return dev_err_probe(dev, ret, "chopin-ts initialization failed\n");
	ts->pm_wq = alloc_ordered_workqueue("chopin_ts_pm", WQ_HIGHPRI);
	if (!ts->pm_wq)
		return -ENOMEM;
	ret = devm_add_action_or_reset(dev, chopin_ts_cleanup, ts);
	if (ret)
		return ret;
	ret = device_init_wakeup(dev, true);
	if (ret)
		dev_warn(dev, "wakeup source unavailable: %d\n", ret);
	smp_store_release(&ts->ready, true);
	ts->touch_class = class_create("touch");
	if (IS_ERR(ts->touch_class)) {
		dev_warn(dev, "touch class unavailable: %ld\n", PTR_ERR(ts->touch_class));
		ts->touch_class = NULL;
	} else {
		struct device *touch_dev;

		touch_dev = device_create_with_groups(ts->touch_class, NULL, 0, ts,
						       touch_groups, "touch_dev");
		if (IS_ERR(touch_dev)) {
			dev_warn(dev, "touch sysfs unavailable: %ld\n", PTR_ERR(touch_dev));
		} else {
			guard(mutex)(&ts->lock);
			ts->touch_dev = touch_dev;
		}
	}
	ts->xmt_misc = (struct miscdevice){
		.minor = MISC_DYNAMIC_MINOR,
		.name = "xiaomi-touch",
		.fops = &xmt_fops,
		.parent = dev,
		.mode = 0660,
	};
	if (!misc_register(&ts->xmt_misc)) {
		ts->xmt_registered = true;
		devm_add_action_or_reset(dev, xmt_unregister, ts);
	}
	mutex_lock(&g_chopin_ts_lock);
	g_chopin_ts = ts;
	mutex_unlock(&g_chopin_ts_lock);
	dev_info(dev, "chopin-ts ready slots=10 irq=%d\n", spi->irq);
	return 0;
}

static const struct of_device_id chopin_ts_of[] = {
	{ .compatible = "novatek,NVT-ts-spi" }, {}
};

static const struct spi_device_id chopin_ts_ids[] = {
	{ "NVT-ts-spi" }, {}
};

static struct spi_driver chopin_ts_driver = {
	.driver = {
		.name = "chopin-touch",
		.dev_groups = chopin_ts_groups,
		.of_match_table = chopin_ts_of,
	},
	.id_table = chopin_ts_ids,
	.probe = chopin_ts_probe,
};
module_spi_driver(chopin_ts_driver);
MODULE_LICENSE("GPL");
