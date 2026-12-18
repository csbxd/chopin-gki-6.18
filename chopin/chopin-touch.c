// SPDX-License-Identifier: GPL-2.0-only
// NT36672C SPI for CSOT K10A. Protocol from Novatek's GPL nt36xxx driver
// (Xiaomi MT6893, drivers/input/touchscreen/NVT36672c). No flash operations.
#include <crypto/sha2.h>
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

#define XMT_MODE_NUM		20
#define XMT_MAX_BUF		256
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
	struct mutex lock;
	atomic_t startup_irqs;
	unsigned int transactions, transfer_errors;
	u32 cur_page;
	int touch_mode[XMT_MODE_NUM];
	bool xmt_registered;
	bool ready;
	u8 tx[132] __aligned(4);
	u8 rx[68] __aligned(4);
};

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

static int nvt_sram(struct chopin_touch *ts, const struct firmware *fw)
{
	int i, ret;
	u8 check[24];

	for (i = 0; i < ARRAY_SIZE(regions); i++) {
		const struct nvt_region *r = &regions[i];
		u32 off = 0;

		if (r->src + r->bytes > fw->size || r->dst + r->bytes > 0x2c000)
			return -EINVAL;
		while (off < r->bytes) {
			u32 addr = r->dst + off;
			u32 n = min3(128U - (addr & 127), r->bytes - off, 24U);

			ret = nvt_write(ts, addr, fw->data + r->src + off, n);
			if (!ret)
				ret = nvt_read(ts, addr, check, n);
			if (ret)
				return ret;
			if (memcmp(check, fw->data + r->src + off, n)) {
				dev_err(&ts->spi->dev, "chopin-ts SRAM mismatch region=%d offset=%u\n",
					i, off);
				return -EBADMSG;
			}
			off += n;
		}
		cond_resched();
	}
	dev_info(&ts->spi->dev, "chopin-ts SRAM verified regions=5 bytes=97960\n");
	return 0;
}

static int nvt_crc_report(struct chopin_touch *ts, const struct firmware *fw)
{
	u8 flags, golden[8], actual[8];
	int ret;

	ret = nvt_read(ts, 0x3f133, &flags, 1);
	if (!ret)
		ret = nvt_read(ts, 0x3f100, golden, sizeof(golden));
	if (!ret)
		ret = nvt_read(ts, 0x3f120, actual, sizeof(actual));
	if (ret)
		return ret;
	dev_info(&ts->spi->dev, "chopin-ts CRC flags=%02x golden=%d ilm=%d dlm=%d\n",
		 flags, !memcmp(golden, fw->data + 24, 8),
		 !memcmp(actual, fw->data + 24, 4), !memcmp(actual + 4, fw->data + 28, 4));
	return 0;
}

static int nvt_start(struct chopin_touch *ts, const struct firmware *fw)
{
	u8 value, info[8];
	int i, ret;

	ret = nvt_reset(ts);
	if (!ret)
		ret = nvt_sram(ts, fw);
	if (ret)
		return ret;
	/* Hardware CRC v2 uses little endian address and length minus one. */
	for (i = 0; i < 2; i++) {
		const u8 *h = fw->data + 12 * i;

		ret = nvt_write(ts, 0x3f128 + 4 * i, h + 4, 3);
		if (!ret)
			ret = nvt_write(ts, i ? 0x3f130 : 0x3f118, h + 8, 3);
		if (!ret)
			ret = nvt_write(ts, 0x3f100 + 4 * i, fw->data + 24 + i * 4, 4);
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
		if (i == 0 || i == 10 || i == 59)
			dev_info(&ts->spi->dev, "chopin-ts reset[%d]=%02x\n", i, value);
		if (value >= 0xa3 && value <= 0xaf)
			break;
	}
	ret = nvt_crc_report(ts, fw);
	if (ret)
		return ret;
	ret = nvt_read(ts, NVT_EVENT + 0x78, info, sizeof(info));
	if (ret)
		return ret;
	dev_info(&ts->spi->dev, "chopin-ts state=%02x fw=%02x/%02x grid=%ux%u\n",
		 value, info[0], info[1], info[2], info[3]);
	if (value < 0xa1 || value > 0xaf)
		return -ETIMEDOUT;
	return info[0] == 11 && info[1] == 244 && info[2] == 16 && info[3] == 36 ?
	       0 : -EBADMSG;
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
	mutex_lock(&ts->lock);
	ret = nvt_read(ts, NVT_EVENT, frame, sizeof(frame));
	ts->transactions++;
	if (ret)
		ts->transfer_errors++;
	mutex_unlock(&ts->lock);
	if (ret)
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
	return sysfs_emit(buf, "reads=%u errors=%u\n", ts->transactions, ts->transfer_errors);
}
static DEVICE_ATTR_RO(bus_stats);

static struct attribute *chopin_ts_attrs[] = {
	&dev_attr_reset_state.attr, &dev_attr_bus_stats.attr, NULL
};
ATTRIBUTE_GROUPS(chopin_ts);

static long xmt_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct chopin_touch *ts = container_of(file->private_data, struct chopin_touch, xmt_misc);
	int __user *ubuf = (int __user *)arg;
	int buf[6] = {};
	int mode, ret = 0;

	if (_IOC_TYPE(cmd) != XMT_IOCTL_MAGIC)
		return -ENOTTY;
	if (copy_from_user(buf, ubuf, sizeof(buf)))
		return -EFAULT;
	mode = buf[0];
	if (mode < 0 || mode >= XMT_MODE_NUM)
		return -EINVAL;
	guard(mutex)(&ts->lock);
	switch (cmd) {
	case XMT_IOC_SET_CUR_VALUE:
	case XMT_IOC_SET_LONG_VALUE: {
		u8 fw_cmd[2] = {};
		bool send = true;

		ts->touch_mode[mode] = buf[1];
		/* Forward real NT36672C firmware commands matching stock 4.14 nt36xxx.c. */
		switch (mode) {
		case 2: /* Touch_UP_THRESHOLD */
			fw_cmd[0] = 0x71;
			fw_cmd[1] = clamp_t(int, buf[1], 0, 4);
			break;
		case 3: /* Touch_Tolerance */
			fw_cmd[0] = 0x70;
			fw_cmd[1] = clamp_t(int, buf[1], 0, 4);
			break;
		case 7: /* Touch_Edge_Filter */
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
		if (send && smp_load_acquire(&ts->ready)) {
			nvt_write(ts, NVT_EVENT + 0x50, fw_cmd, sizeof(fw_cmd));
			nvt_page(ts, NVT_EVENT);
		}
		break;
	}
	case XMT_IOC_RESET_MODE:
		ts->touch_mode[mode] = 0;
		break;
	case XMT_IOC_GET_CUR_VALUE:
		buf[0] = ts->touch_mode[mode];
		ret = copy_to_user(ubuf, buf, sizeof(int)) ? -EFAULT : 0;
		break;
	case XMT_IOC_GET_DEF_VALUE:
	case XMT_IOC_GET_MIN_VALUE:
		buf[0] = 0;
		ret = copy_to_user(ubuf, buf, sizeof(int)) ? -EFAULT : 0;
		break;
	case XMT_IOC_GET_MAX_VALUE:
		buf[0] = (mode == 8) ? 3 : (mode == 9 ? 240 : 1);
		ret = copy_to_user(ubuf, buf, sizeof(int)) ? -EFAULT : 0;
		break;
	case XMT_IOC_GET_MODE_VALUE:
		buf[0] = ts->touch_mode[mode];
		buf[1] = 0;
		buf[2] = 0;
		buf[3] = (mode == 8) ? 3 : (mode == 9 ? 240 : 1);
		ret = copy_to_user(ubuf, buf, 4 * sizeof(int)) ? -EFAULT : 0;
		break;
	default:
		return -ENOTTY;
	}
	return ret;
}

static const struct file_operations xmt_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = xmt_ioctl,
};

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
	spi_set_drvdata(spi, ts);
	ret = request_firmware_direct(&fw, NVT_FW, dev);
	if (ret)
		return dev_err_probe(dev, ret, "chopin-ts missing private ramdisk firmware\n");
	sha256(fw->data, fw->size, digest);
	if (fw->size != 139264 || memcmp(hash, digest, sizeof(hash))) {
		release_firmware(fw);
		return dev_err_probe(dev, -EBADMSG, "chopin-ts unexpected firmware\n");
	}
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
		ret = nvt_start(ts, fw);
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
	smp_store_release(&ts->ready, true);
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
