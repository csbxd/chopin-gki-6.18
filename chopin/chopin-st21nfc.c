// SPDX-License-Identifier: GPL-2.0-only
// ST21 I2C transport for the ST Android HAL on the K10A.
// ioctl numbers and reset timing follow the STMicroelectronics GPL driver.
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/poll.h>
#include <linux/uaccess.h>

#define ST21_IO(nr)	_IO(0xea, nr)
#define ST21_OLD(nr)	_IOR(0xea, nr, unsigned int)

struct chopin_st21 {
	struct miscdevice misc;
	struct kref refs;
	struct mutex io;
	wait_queue_head_t wait;
	struct gpio_desc *ready, *reset;
	struct i2c_client *client;
	atomic_t armed;
	bool opened;
	unsigned int trigger;
	u8 frame[260];
	u64 rx, tx, errors;
	u32 rx_nack, tx_nack, timeouts, resumed, groups;
	unsigned int pending;
	unsigned long retry_until;
};

/* The Android HAL owns retries. Observe consecutive transfers of the same
 * direction and length, without logging frames or replaying NCI commands.
 */
static int st21_result(struct chopin_st21 *st, bool read, size_t len, int result)
{
	unsigned int tag = read ? len : len + sizeof(st->frame);
	bool retry = st->pending == tag && time_before_eq(jiffies, st->retry_until);

	if (result == len) {
		st->resumed += retry;
		st->pending = 0;
		return 0;
	}
	st->errors++;
	st->groups += !retry;
	st->pending = tag;
	st->retry_until = jiffies + msecs_to_jiffies(30);
	if (result == -ENXIO) {
		if (read)
			st->rx_nack++;
		else
			st->tx_nack++;
	} else if (result == -ETIMEDOUT) {
		st->timeouts++;
	}
	return result < 0 ? result : -EIO;
}

static void st21_free(struct kref *refs)
{
	kfree(container_of(refs, struct chopin_st21, refs));
}

static void st21_put(void *data)
{
	struct chopin_st21 *st = data;

	kref_put(&st->refs, st21_free);
}

static void st21_mask(struct chopin_st21 *st)
{
	if (atomic_xchg(&st->armed, 0))
		disable_irq_nosync(st->client->irq);
}

static irqreturn_t st21_notify(int irq, void *data)
{
	struct chopin_st21 *st = data;

	/* The controller holds READY until the HAL drains the response. */
	st21_mask(st);
	wake_up_interruptible_poll(&st->wait, EPOLLIN | EPOLLRDNORM);
	return IRQ_HANDLED;
}

static __poll_t st21_poll(struct file *file, poll_table *wait)
{
	struct chopin_st21 *st = file->private_data;
	__poll_t result = 0;
	int ready;

	poll_wait(file, &st->wait, wait);
	mutex_lock(&st->io);
	if (!st->client) {
		result = EPOLLERR | EPOLLHUP;
		goto out;
	}
	ready = gpiod_get_value(st->ready);
	if (ready == 0 && !atomic_xchg(&st->armed, 1)) {
		enable_irq(st->client->irq);
		/* Cover an edge between checking READY and unmasking the IRQ. */
		ready = gpiod_get_value(st->ready);
	}
	if (ready != 0) {
		st21_mask(st);
		result = ready < 0 ? EPOLLERR : EPOLLIN | EPOLLRDNORM;
	}
out:
	mutex_unlock(&st->io);
	return result;
}

static ssize_t st21_read(struct file *file, char __user *buf, size_t n, loff_t *off)
{
	struct chopin_st21 *st = file->private_data;
	int ret;

	if (!n)
		return 0;
	n = min(n, sizeof(st->frame));
	guard(mutex)(&st->io);
	if (!st->client)
		return -ENODEV;
	ret = gpiod_get_value(st->ready);
	if (ret < 0)
		return ret;
	if (ret) {
		st21_mask(st);
		ret = i2c_master_recv(st->client, st->frame, n);
		ret = st21_result(st, true, n, ret);
		if (ret)
			return ret;
		st->rx += n;
	} else {
		/* ST's HAL expects idle octets on reads without READY. */
		memset(st->frame, 0x7e, n);
	}
	return copy_to_user(buf, st->frame, n) ? -EFAULT : (ssize_t)n;
}

static ssize_t st21_write(struct file *file, const char __user *buf, size_t n, loff_t *off)
{
	struct chopin_st21 *st = file->private_data;
	int ret;

	if (!n)
		return 0;
	if (n > sizeof(st->frame))
		return -EMSGSIZE;
	guard(mutex)(&st->io);
	if (!st->client)
		return -ENODEV;
	if (copy_from_user(st->frame, buf, n))
		return -EFAULT;
	ret = i2c_master_send(st->client, st->frame, n);
	ret = st21_result(st, false, n, ret);
	if (ret)
		return ret;
	st->tx += n;
	return n;
}

static long st21_ioctl(struct file *file, unsigned int cmd, unsigned long argument)
{
	struct chopin_st21 *st = file->private_data;
	unsigned int trigger;
	int ret;

	guard(mutex)(&st->io);
	if (!st->client)
		return -ENODEV;
	switch (cmd) {
	case ST21_IO(1):
	case ST21_OLD(1):
		return gpiod_get_value(st->ready);
	case ST21_IO(2):
	case ST21_OLD(2):
		st21_mask(st);
		gpiod_set_value(st->reset, 0);
		msleep(20);
		gpiod_set_value(st->reset, 1);
		usleep_range(10000, 11000);
		gpiod_set_value(st->reset, 0);
		msleep(20);
		gpiod_set_value(st->reset, 1);
		/* READY may float high during controller initialization. Leave
		 * the level IRQ masked until the ST firmware can answer reads.
		 */
		msleep(230);
		return 0;
	case ST21_IO(3):
	case ST21_OLD(3):
	case ST21_IO(5):
	case ST21_OLD(5):
		trigger = _IOC_NR(cmd) == 3 ? IRQ_TYPE_EDGE_RISING : IRQ_TYPE_LEVEL_HIGH;
		if (trigger == st->trigger)
			return 0;
		st21_mask(st);
		synchronize_irq(st->client->irq);
		ret = irq_set_irq_type(st->client->irq, trigger);
		if (!ret)
			st->trigger = trigger;
		return ret;
	case ST21_IO(7):
	case ST21_OLD(7):
		return st->trigger;
	default:
		/* No bootstrap recovery pulses or embedded SE switching. */
		return -ENOTTY;
	}
}

static int st21_open(struct inode *inode, struct file *file)
{
	struct chopin_st21 *st = container_of(file->private_data, struct chopin_st21, misc);

	guard(mutex)(&st->io);
	if (!st->client)
		return -ENODEV;
	if (st->opened)
		return -EBUSY;
	kref_get(&st->refs);
	st->opened = true;
	file->private_data = st;
	return nonseekable_open(inode, file);
}

static int st21_release(struct inode *inode, struct file *file)
{
	struct chopin_st21 *st = file->private_data;

	mutex_lock(&st->io);
	if (st->client)
		st21_mask(st);
	memzero_explicit(st->frame, sizeof(st->frame));
	st->pending = 0;
	st->opened = false;
	mutex_unlock(&st->io);
	st21_put(st);
	return 0;
}

static const struct file_operations st21_ops = {
	.owner = THIS_MODULE,
	.open = st21_open,
	.release = st21_release,
	.poll = st21_poll,
	.read = st21_read,
	.write = st21_write,
	.unlocked_ioctl = st21_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = st21_ioctl,
#endif
};

static ssize_t transfers_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_st21 *st = dev_get_drvdata(dev);

	guard(mutex)(&st->io);
	return sysfs_emit(buf, "rx=%llu tx=%llu errors=%llu trigger=%u open=%u "
			  "rx_nack=%u tx_nack=%u timeouts=%u groups=%u resumed=%u\n",
			  st->rx, st->tx, st->errors, st->trigger, st->opened,
			  st->rx_nack, st->tx_nack, st->timeouts, st->groups, st->resumed);
}
static DEVICE_ATTR_RO(transfers);

static int st21_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct chopin_st21 *st;
	int ret;

	if (client->addr != 8 || client->irq <= 0 ||
	    !i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -EINVAL;
	st = kzalloc(sizeof(*st), GFP_KERNEL);
	if (!st)
		return -ENOMEM;
	kref_init(&st->refs);
	mutex_init(&st->io);
	init_waitqueue_head(&st->wait);
	ret = devm_add_action_or_reset(dev, st21_put, st);
	if (ret)
		return ret;
	st->client = client;
	i2c_set_clientdata(client, st);
	st->ready = devm_gpiod_get(dev, "irq", GPIOD_IN);
	if (IS_ERR(st->ready))
		return dev_err_probe(dev, PTR_ERR(st->ready), "IRQ GPIO\n");
	if (gpiod_to_irq(st->ready) != client->irq || gpiod_cansleep(st->ready))
		return -EINVAL;
	st->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(st->reset))
		return dev_err_probe(dev, PTR_ERR(st->reset), "reset GPIO\n");
	if (gpiod_cansleep(st->reset))
		return -EINVAL;
	st->trigger = IRQ_TYPE_LEVEL_HIGH;
	ret = devm_request_irq(dev, client->irq, st21_notify,
			       IRQF_TRIGGER_HIGH | IRQF_NO_AUTOEN, "chopin-st21", st);
	if (ret)
		return dev_err_probe(dev, ret, "READY interrupt\n");
	ret = device_create_file(dev, &dev_attr_transfers);
	if (ret)
		return ret;
	st->misc = (struct miscdevice) {
		.minor = MISC_DYNAMIC_MINOR,
		.name = "st21nfc",
		.fops = &st21_ops,
		.parent = dev,
	};
	ret = misc_register(&st->misc);
	if (ret)
		device_remove_file(dev, &dev_attr_transfers);
	return ret;
}

static void st21_remove(struct i2c_client *client)
{
	struct chopin_st21 *st = i2c_get_clientdata(client);

	misc_deregister(&st->misc);
	device_remove_file(&client->dev, &dev_attr_transfers);
	mutex_lock(&st->io);
	st21_mask(st);
	synchronize_irq(client->irq);
	st->client = NULL;
	mutex_unlock(&st->io);
	wake_up_interruptible_poll(&st->wait, EPOLLERR | EPOLLHUP);
}

static const struct of_device_id st21_of[] = {
	{ .compatible = "xiaomi,chopin-st21nfc" },
	{}
};
MODULE_DEVICE_TABLE(of, st21_of);

static struct i2c_driver st21_driver = {
	.driver = {
		.name = "chopin-st21nfc",
		.of_match_table = st21_of,
		.suppress_bind_attrs = true,
	},
	.probe = st21_probe,
	.remove = st21_remove,
};
module_i2c_driver(st21_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin ST21 Android NFC transport");
