// SPDX-License-Identifier: GPL-2.0-only
/*
 * ST54H eSE SPI driver for Xiaomi Redmi Note 10 Pro 5G (chopin / MT6893).
 * Exposes /dev/st54spi for mtk_secure_element_hal_service with standard
 * spidev read/write/ioctl + ST54SPI power-reset control on GPIO 13.
 */
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>
#include <linux/spi/spidev.h>
#include <linux/uaccess.h>

#define ST54SPI_BUFSIZE		4096
#define ST54SPI_MODE_MASK	(SPI_CPHA | SPI_CPOL | SPI_CS_HIGH | SPI_LSB_FIRST | \
				 SPI_3WIRE | SPI_LOOP | SPI_NO_CS | SPI_READY)
#define ST54SPI_IOC_RD_POWER	_IOR(SPI_IOC_MAGIC, 99, __u32)
#define ST54SPI_IOC_WR_POWER	_IOW(SPI_IOC_MAGIC, 99, __u32)

struct chopin_st54spi {
	struct spi_device *spi;
	struct miscdevice misc;
	struct gpio_desc *reset_gpio;
	struct pinctrl *pinctrl;
	struct pinctrl_state *pins_idle;
	struct pinctrl_state *pins_spi;
	struct mutex lock;
	u8 *tx_buf;
	u8 *rx_buf;
	u32 speed_hz;
	u32 power_state;
	u8 bits_per_word;
	bool registered;
};

static void st54spi_set_power(struct chopin_st54spi *st, u32 on)
{
	if (on) {
		if (st->pinctrl && st->pins_spi)
			pinctrl_select_state(st->pinctrl, st->pins_spi);
		if (st->reset_gpio) {
			gpiod_set_value_cansleep(st->reset_gpio, 0);
			usleep_range(5000, 6000);
			gpiod_set_value_cansleep(st->reset_gpio, 1);
			usleep_range(5000, 6000);
		}
		st->power_state = 1;
	} else {
		if (st->reset_gpio)
			gpiod_set_value_cansleep(st->reset_gpio, 0);
		if (st->pinctrl && st->pins_idle)
			pinctrl_select_state(st->pinctrl, st->pins_idle);
		st->power_state = 0;
	}
}

static ssize_t st54spi_read(struct file *filp, char __user *buf, size_t count, loff_t *f_pos)
{
	struct chopin_st54spi *st = container_of(filp->private_data, struct chopin_st54spi, misc);
	struct spi_transfer t = {};
	struct spi_message m;
	int ret;

	if (!count || count > ST54SPI_BUFSIZE)
		return -EMSGSIZE;

	guard(mutex)(&st->lock);
	t.rx_buf = st->rx_buf;
	t.len = count;
	t.speed_hz = st->speed_hz;
	t.bits_per_word = st->bits_per_word;
	spi_message_init(&m);
	spi_message_add_tail(&t, &m);
	ret = spi_sync(st->spi, &m);
	if (ret)
		return ret;
	if (copy_to_user(buf, st->rx_buf, count))
		return -EFAULT;
	return count;
}

static ssize_t st54spi_write(struct file *filp, const char __user *buf, size_t count, loff_t *f_pos)
{
	struct chopin_st54spi *st = container_of(filp->private_data, struct chopin_st54spi, misc);
	struct spi_transfer t = {};
	struct spi_message m;
	int ret;

	if (!count || count > ST54SPI_BUFSIZE)
		return -EMSGSIZE;

	guard(mutex)(&st->lock);
	if (copy_from_user(st->tx_buf, buf, count))
		return -EFAULT;
	t.tx_buf = st->tx_buf;
	t.len = count;
	t.speed_hz = st->speed_hz;
	t.bits_per_word = st->bits_per_word;
	spi_message_init(&m);
	spi_message_add_tail(&t, &m);
	ret = spi_sync(st->spi, &m);
	return ret ? ret : (ssize_t)count;
}

static long st54spi_message(struct chopin_st54spi *st, struct spi_ioc_transfer __user *u_xfers,
			    unsigned int n_xfers)
{
	struct spi_ioc_transfer *ioc;
	struct spi_transfer *k_xfers;
	struct spi_message msg;
	unsigned int i;
	size_t total = 0;
	long ret = 0;

	if (!n_xfers || n_xfers > 16)
		return -EINVAL;
	ioc = memdup_array_user(u_xfers, n_xfers, sizeof(*ioc));
	if (IS_ERR(ioc))
		return PTR_ERR(ioc);
	k_xfers = kcalloc(n_xfers, sizeof(*k_xfers), GFP_KERNEL);
	if (!k_xfers) {
		kfree(ioc);
		return -ENOMEM;
	}

	spi_message_init(&msg);
	for (i = 0; i < n_xfers; i++) {
		if (ioc[i].len > ST54SPI_BUFSIZE - total) {
			ret = -EMSGSIZE;
			goto out;
		}
		if (ioc[i].tx_buf) {
			if (copy_from_user(st->tx_buf + total, u64_to_user_ptr(ioc[i].tx_buf),
					   ioc[i].len)) {
				ret = -EFAULT;
				goto out;
			}
			k_xfers[i].tx_buf = st->tx_buf + total;
		}
		if (ioc[i].rx_buf)
			k_xfers[i].rx_buf = st->rx_buf + total;
		k_xfers[i].len = ioc[i].len;
		k_xfers[i].cs_change = !!ioc[i].cs_change;
		k_xfers[i].bits_per_word = ioc[i].bits_per_word ?: st->bits_per_word;
		k_xfers[i].speed_hz = ioc[i].speed_hz ?: st->speed_hz;
		spi_message_add_tail(&k_xfers[i], &msg);
		total += ioc[i].len;
	}

	ret = spi_sync(st->spi, &msg);
	if (ret)
		goto out;

	total = 0;
	for (i = 0; i < n_xfers; i++) {
		if (ioc[i].rx_buf &&
		    copy_to_user(u64_to_user_ptr(ioc[i].rx_buf), st->rx_buf + total, ioc[i].len)) {
			ret = -EFAULT;
			goto out;
		}
		total += ioc[i].len;
	}
	ret = total;
out:
	kfree(k_xfers);
	kfree(ioc);
	return ret;
}

static long st54spi_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct chopin_st54spi *st = container_of(filp->private_data, struct chopin_st54spi, misc);
	u32 tmp;
	int ret = 0;

	if (_IOC_TYPE(cmd) != SPI_IOC_MAGIC)
		return -ENOTTY;

	guard(mutex)(&st->lock);
	switch (cmd) {
	case SPI_IOC_RD_MODE:
		return put_user(st->spi->mode & ST54SPI_MODE_MASK, (__u8 __user *)arg);
	case SPI_IOC_RD_MODE32:
		return put_user(st->spi->mode & ST54SPI_MODE_MASK, (__u32 __user *)arg);
	case SPI_IOC_WR_MODE:
		if (get_user(tmp, (__u8 __user *)arg))
			return -EFAULT;
		st->spi->mode = (st->spi->mode & ~ST54SPI_MODE_MASK) | (tmp & ST54SPI_MODE_MASK);
		return spi_setup(st->spi);
	case SPI_IOC_WR_MODE32:
		if (get_user(tmp, (__u32 __user *)arg))
			return -EFAULT;
		st->spi->mode = (st->spi->mode & ~ST54SPI_MODE_MASK) | (tmp & ST54SPI_MODE_MASK);
		return spi_setup(st->spi);
	case SPI_IOC_RD_LSB_FIRST:
		return put_user((st->spi->mode & SPI_LSB_FIRST) ? 1 : 0, (__u8 __user *)arg);
	case SPI_IOC_WR_LSB_FIRST:
		if (get_user(tmp, (__u8 __user *)arg))
			return -EFAULT;
		if (tmp)
			st->spi->mode |= SPI_LSB_FIRST;
		else
			st->spi->mode &= ~SPI_LSB_FIRST;
		return spi_setup(st->spi);
	case SPI_IOC_RD_BITS_PER_WORD:
		return put_user(st->bits_per_word, (__u8 __user *)arg);
	case SPI_IOC_WR_BITS_PER_WORD:
		if (get_user(tmp, (__u8 __user *)arg))
			return -EFAULT;
		st->bits_per_word = tmp ?: 8;
		st->spi->bits_per_word = st->bits_per_word;
		return spi_setup(st->spi);
	case SPI_IOC_RD_MAX_SPEED_HZ:
		return put_user(st->speed_hz, (__u32 __user *)arg);
	case SPI_IOC_WR_MAX_SPEED_HZ:
		if (get_user(tmp, (__u32 __user *)arg))
			return -EFAULT;
		if (!tmp || tmp > st->spi->max_speed_hz)
			tmp = st->spi->max_speed_hz;
		st->speed_hz = tmp;
		return 0;
	case ST54SPI_IOC_RD_POWER:
		return put_user(st->power_state, (__u32 __user *)arg);
	case ST54SPI_IOC_WR_POWER:
		if (get_user(tmp, (__u32 __user *)arg))
			return -EFAULT;
		st54spi_set_power(st, !!tmp);
		return 0;
	default:
		if (_IOC_NR(cmd) == _IOC_NR(SPI_IOC_MESSAGE(0)) &&
		    _IOC_DIR(cmd) == _IOC_WRITE) {
			unsigned int sz = _IOC_SIZE(cmd);

			if (sz % sizeof(struct spi_ioc_transfer))
				return -EINVAL;
			return st54spi_message(st, (struct spi_ioc_transfer __user *)arg,
					       sz / sizeof(struct spi_ioc_transfer));
		}
		ret = -ENOTTY;
		break;
	}
	return ret;
}

static int st54spi_open(struct inode *inode, struct file *filp)
{
	struct chopin_st54spi *st = container_of(filp->private_data, struct chopin_st54spi, misc);

	guard(mutex)(&st->lock);
	if (st->pinctrl && st->pins_spi)
		pinctrl_select_state(st->pinctrl, st->pins_spi);
	return 0;
}

static int st54spi_release(struct inode *inode, struct file *filp)
{
	struct chopin_st54spi *st = container_of(filp->private_data, struct chopin_st54spi, misc);

	guard(mutex)(&st->lock);
	if (st->pinctrl && st->pins_idle)
		pinctrl_select_state(st->pinctrl, st->pins_idle);
	return 0;
}

static const struct file_operations st54spi_fops = {
	.owner = THIS_MODULE,
	.open = st54spi_open,
	.release = st54spi_release,
	.read = st54spi_read,
	.write = st54spi_write,
	.unlocked_ioctl = st54spi_ioctl,
	.compat_ioctl = st54spi_ioctl,
};

static void st54spi_deregister(void *data)
{
	struct chopin_st54spi *st = data;

	if (st->registered) {
		misc_deregister(&st->misc);
		st->registered = false;
	}
}

static int chopin_st54spi_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct chopin_st54spi *st;
	int ret;

	st = devm_kzalloc(dev, sizeof(*st), GFP_KERNEL);
	if (!st)
		return -ENOMEM;
	st->tx_buf = devm_kzalloc(dev, ST54SPI_BUFSIZE, GFP_KERNEL);
	st->rx_buf = devm_kzalloc(dev, ST54SPI_BUFSIZE, GFP_KERNEL);
	if (!st->tx_buf || !st->rx_buf)
		return -ENOMEM;

	mutex_init(&st->lock);
	st->spi = spi;
	st->bits_per_word = 8;
	st->speed_hz = spi->max_speed_hz ?: 5000000;
	spi->bits_per_word = 8;
	spi_set_drvdata(spi, st);

	st->pinctrl = devm_pinctrl_get(dev);
	if (!IS_ERR(st->pinctrl)) {
		st->pins_idle = pinctrl_lookup_state(st->pinctrl, "pinctrl_state_mode_idle");
		if (IS_ERR(st->pins_idle))
			st->pins_idle = NULL;
		st->pins_spi = pinctrl_lookup_state(st->pinctrl, "pinctrl_state_mode_spi");
		if (IS_ERR(st->pins_spi))
			st->pins_spi = NULL;
		if (st->pins_idle)
			pinctrl_select_state(st->pinctrl, st->pins_idle);
	} else {
		st->pinctrl = NULL;
	}

	st->reset_gpio = devm_gpiod_get_optional(dev, "power_nreset-std", GPIOD_OUT_LOW);
	if (IS_ERR(st->reset_gpio))
		st->reset_gpio = NULL;

	st->misc = (struct miscdevice){
		.minor = MISC_DYNAMIC_MINOR,
		.name = "st54spi",
		.fops = &st54spi_fops,
		.parent = dev,
		.mode = 0660,
	};
	ret = misc_register(&st->misc);
	if (ret)
		return ret;
	st->registered = true;
	ret = devm_add_action_or_reset(dev, st54spi_deregister, st);
	if (ret)
		return ret;
	dev_info(dev, "chopin-st54spi ready (/dev/st54spi, max_hz=%u)\n", st->speed_hz);
	return 0;
}

static const struct of_device_id chopin_st54spi_of[] = {
	{ .compatible = "st,st54spi" },
	{}
};
MODULE_DEVICE_TABLE(of, chopin_st54spi_of);

static const struct spi_device_id chopin_st54spi_ids[] = {
	{ "st54spi" },
	{}
};
MODULE_DEVICE_TABLE(spi, chopin_st54spi_ids);

static struct spi_driver chopin_st54spi_driver = {
	.driver = {
		.name = "chopin-st54spi",
		.of_match_table = chopin_st54spi_of,
	},
	.id_table = chopin_st54spi_ids,
	.probe = chopin_st54spi_probe,
};
module_spi_driver(chopin_st54spi_driver);
MODULE_DESCRIPTION("Chopin ST54H eSE SPI driver");
MODULE_LICENSE("GPL");
