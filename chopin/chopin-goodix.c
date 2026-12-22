// SPDX-License-Identifier: GPL-2.0-only
/*
 * Side fingerprint hardware control for the MT6891 K10A. The paired vendor
 * biometric HAL and the secure world own all sensor traffic. No SPI read,
 * image, matching, input injection or general PMIC operations are exported.
 */
#include <linux/clk.h>
#include <linux/crc8.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netlink.h>
#include <linux/of.h>
#include <linux/pm_wakeup.h>
#include <linux/uaccess.h>
#include <net/netlink.h>
#include <net/sock.h>

/* gf_spi_tee.h and GF_NETLINK_ROUTE of the shipping 4.14 driver. */
#define SIDE_INIT	_IOR('g', 0, u8)
#define SIDE_EXIT	_IO('g', 1)
#define SIDE_RESET	_IO('g', 2)
#define SIDE_IRQ_ON	_IO('g', 3)
#define SIDE_IRQ_OFF	_IO('g', 4)
#define SIDE_CLK_ON	_IOW('g', 5, u32)
#define SIDE_CLK_OFF	_IO('g', 6)
#define SIDE_POWER_ON	_IO('g', 7)
#define SIDE_POWER_OFF	_IO('g', 8)
#define SIDE_SLEEP	_IO('g', 10)
#define SIDE_FW_INFO	_IOR('g', 11, u8)
#define SIDE_CHIP_INFO	_IOW('g', 13, u8[8])
#define SIDE_ROUTE	29
#define SIDE_VFP_ADDR	0x64
#define VFP_CTRL	0x17
#define VFP_VSEL	0x1b
#define VFP_3V3		0xd0
#define VFP_ENABLE	BIT(6)
#define VFP_GOOD	BIT(2)

/* One fixed peripheral. Keep open-file state independent of devres. */
static DEFINE_MUTEX(side_lock);
static struct i2c_client *side_client;
static struct clk *side_spi;
static struct gpio_desc *side_reset;
static struct sock *side_nl;
static struct file *side_owner;
static pid_t side_tgid;
static u32 side_port;
static bool side_initialized, side_clocked, side_enabled;
static u32 opens, starts, resets, clocks, registered, reports, unsupported;
static u32 fw_queries, last_unsupported;
DECLARE_CRC8_TABLE(side_crc);

/* Same wire format as the MT6360 MFD. One data byte plus CRC, and a
 * trailing dummy byte for writes. VFP is LDO1 in the merged DTBO only.
 */
static int vfp_read(struct i2c_client *client, u8 reg, u8 *value)
{
	u8 data[4] = { (SIDE_VFP_ADDR << 1) | 1, reg };
	int ret;

	if (reg != VFP_CTRL && reg != VFP_VSEL)
		return -EINVAL;
	ret = i2c_smbus_read_i2c_block_data(client, reg, 2, data + 2);
	if (ret != 2)
		return ret < 0 ? ret : -EIO;
	if (data[3] != crc8(side_crc, data, 3, 0))
		return -EBADMSG;
	*value = data[2];
	return 0;
}

static int vfp_update(struct i2c_client *client, u8 reg, u8 val)
{
	u8 data[5] = { SIDE_VFP_ADDR << 1, reg, val };

	if (reg != VFP_CTRL && (reg != VFP_VSEL || val != VFP_3V3))
		return -EINVAL;
	data[3] = crc8(side_crc, data, 3, 0);
	return i2c_smbus_write_i2c_block_data(client, reg, 3, data + 2);
}

static int vfp_prepare(struct i2c_client *client)
{
	struct device_node *node;
	struct i2c_client *pmu;
	u8 ctrl, sel;
	int ret;

	node = of_parse_phandle(client->dev.of_node, "xiaomi,pmu", 0);
	if (!node)
		return -EINVAL;
	pmu = of_find_i2c_device_by_node(node);
	of_node_put(node);
	if (!pmu)
		return -EPROBE_DEFER;
	ret = pmu->addr == 0x34 && pmu->adapter == client->adapter ?
	      i2c_smbus_read_byte_data(pmu, 0) : -ENODEV;
	put_device(&pmu->dev);
	if (ret != 0x53)
		return -ENODEV;
	crc8_populate_msb(side_crc, 0x07);
	ret = vfp_read(client, VFP_CTRL, &ctrl);
	if (!ret)
		ret = vfp_read(client, VFP_VSEL, &sel);
	if (ret)
		return ret;
	dev_info(&client->dev, "VFP handoff sel=%02x on=%d good=%d\n",
		 sel, !!(ctrl & VFP_ENABLE), !!(ctrl & VFP_GOOD));
	/* Only the documented LK 1.8 V state and the vendor 3.3 V setting.
	 * LDO1 is always on in the shipping DT. Never cycle any other rail.
	 */
	if (sel != VFP_3V3) {
		if (sel < 0x3a || sel > 0x40)
			return -ERANGE;
		ret = vfp_update(client, VFP_VSEL, VFP_3V3);
		if (ret)
			return ret;
	}
	if (!(ctrl & VFP_ENABLE)) {
		ret = vfp_update(client, VFP_CTRL, ctrl | VFP_ENABLE);
		if (ret)
			return ret;
	}
	usleep_range(3000, 4000);
	if (vfp_read(client, VFP_VSEL, &sel) || vfp_read(client, VFP_CTRL, &ctrl) ||
	    sel != VFP_3V3 || !(ctrl & VFP_ENABLE) || !(ctrl & VFP_GOOD))
		return -EIO;
	return 0;
}

static void side_pulse(unsigned int low)
{
	gpiod_set_value_cansleep(side_reset, 1);
	msleep(low);
	gpiod_set_value_cansleep(side_reset, 0);
	msleep(60);
	resets++;
}

static void side_interrupt(bool on)
{
	if (on == side_enabled)
		return;
	if (on)
		enable_irq(side_client->irq);
	else
		disable_irq(side_client->irq);
	side_enabled = on;
}

static int side_clock(bool on)
{
	int rc;

	if (on == side_clocked)
		return 0;
	if (on) {
		rc = clk_prepare_enable(side_spi);
		if (rc)
			return rc;
		clocks++;
	} else {
		clk_disable_unprepare(side_spi);
	}
	side_clocked = on;
	return 0;
}

/* Accept a listener only from the current device owner. Do not trust a
 * message header's user-supplied pid or use multicast for sensor events.
 */
static void side_listener(struct sk_buff *skb)
{
	if (!skb || !nlmsg_ok(nlmsg_hdr(skb), skb->len) ||
	    !uid_eq(NETLINK_CB(skb).creds.uid, KUIDT_INIT(1000)))
		return;
	guard(mutex)(&side_lock);
	if (side_client && side_owner && current->tgid == side_tgid &&
	    NETLINK_CB(skb).portid) {
		WRITE_ONCE(side_port, NETLINK_CB(skb).portid);
		registered++;
	}
}

static irqreturn_t side_irq(int irq, void *data)
{
	struct i2c_client *client = data;
	u32 port = READ_ONCE(side_port);
	struct sk_buff *skb;
	struct nlmsghdr *nlh;

	pm_wakeup_event(&client->dev, 2000);
	if (!port)
		return IRQ_HANDLED;
	skb = nlmsg_new(16, GFP_KERNEL);
	if (!skb)
		return IRQ_HANDLED;
	nlh = nlmsg_put(skb, 0, 0, 0, 16, 0);
	if (!nlh) {
		kfree_skb(skb);
		return IRQ_HANDLED;
	}
	memset(nlmsg_data(nlh), 0, 16);
	*(u8 *)nlmsg_data(nlh) = 1; /* GF_NETLINK_IRQ */
	if (netlink_unicast(side_nl, skb, port, MSG_DONTWAIT) >= 0)
		WRITE_ONCE(reports, reports + 1);
	return IRQ_HANDLED;
}

static void side_end(void)
{
	side_interrupt(false);
	side_clock(false);
	WRITE_ONCE(side_port, 0);
	side_initialized = false;
}

static int side_open(struct inode *inode, struct file *file)
{
	if (!uid_eq(current_euid(), KUIDT_INIT(1000)))
		return -EACCES;
	guard(mutex)(&side_lock);
	if (!side_client)
		return -ENODEV;
	if (side_owner)
		return -EBUSY;
	side_owner = file;
	side_tgid = current->tgid;
	opens++;
	return 0;
}

static long side_ioctl(struct file *file, unsigned int op, unsigned long arg)
{
	if (!uid_eq(current_euid(), KUIDT_INIT(1000)))
		return -EACCES;
	guard(mutex)(&side_lock);
	if (!side_client || side_owner != file || current->tgid != side_tgid)
		return -ENODEV;
	switch (op) {
	case SIDE_INIT:
		if (put_user((u8)SIDE_ROUTE, (u8 __user *)arg))
			return -EFAULT;
		side_initialized = true;
		starts++;
		return 0;
	case SIDE_EXIT:
		side_end();
		return 0;
	case SIDE_RESET:
		side_pulse(5);
		return 0;
	case SIDE_CLK_ON:
	case SIDE_CLK_OFF:
		return side_clock(op == SIDE_CLK_ON);
	case SIDE_IRQ_ON:
	case SIDE_IRQ_OFF:
		if (!side_initialized)
			return -EINVAL;
		side_interrupt(op == SIDE_IRQ_ON);
		return 0;
	case SIDE_POWER_ON:
	case SIDE_POWER_OFF:
		/* The always-on LDO is never switched by the HAL. */
		return 0;
	case SIDE_SLEEP:
		side_interrupt(false);
		return 0;
	case SIDE_FW_INFO:
		/* gf_spi_tee returns the driver's pending update flag, not the
		 * firmware version or a verification result. Only OSWEGO-type
		 * devices support an AP update queue. This K10A has none.
		 */
		fw_queries++;
		return put_user((u8)0, (u8 __user *)arg);
	case SIDE_CHIP_INFO:
		/* An informational report from the HAL. No payload retained. */
		return 0;
	default:
		unsupported++;
		last_unsupported = _IOC_TYPE(op) == 'g' ? _IOC_NR(op) : 255;
		return -ENOTTY;
	}
}

static int side_release(struct inode *inode, struct file *file)
{
	guard(mutex)(&side_lock);
	if (file == side_owner) {
		if (side_client)
			side_end();
		side_owner = NULL;
		side_tgid = 0;
	}
	return 0;
}

static const struct file_operations side_ops = {
	.owner = THIS_MODULE,
	.open = side_open,
	.release = side_release,
	.unlocked_ioctl = side_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};
static struct miscdevice side_node = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "goodix_fp",
	.fops = &side_ops,
	.mode = 0600,
};

static ssize_t side_stats_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	guard(mutex)(&side_lock);
	return sysfs_emit(buf, "vfp=3300000 open=%u init=%u reset=%u clock=%u listener=%u reports=%u unsupported=%u fw_queries=%u unsupported_op=%u\n",
			  opens, starts, resets, clocks, registered, READ_ONCE(reports),
			  unsupported, fw_queries, last_unsupported);
}
static DEVICE_ATTR_ADMIN_RO(side_stats);

static int side_probe(struct i2c_client *client)
{
	struct netlink_kernel_cfg cfg = { .input = side_listener };
	struct device *dev = &client->dev;
	int rc;

	if (!of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(of_root, "xiaomi,chopin-vm-session") ||
	    client->addr != SIDE_VFP_ADDR || client->irq <= 0 ||
	    !i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_I2C_BLOCK))
		return -ENODEV;
	if (side_client)
		return -EBUSY;
	side_spi = devm_clk_get(dev, "spi1");
	if (IS_ERR(side_spi))
		return dev_err_probe(dev, PTR_ERR(side_spi), "SPI1 clock\n");
	side_reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(side_reset))
		return dev_err_probe(dev, PTR_ERR(side_reset), "reset GPIO\n");
	rc = vfp_prepare(client);
	if (rc)
		return dev_err_probe(dev, rc, "VFP verification\n");
	side_pulse(15);
	rc = devm_request_threaded_irq(dev, client->irq, NULL, side_irq,
				      IRQF_TRIGGER_RISING | IRQF_ONESHOT | IRQF_NO_AUTOEN,
				      "chopin-goodix", client);
	if (rc)
		return dev_err_probe(dev, rc, "fingerprint interrupt\n");
	rc = device_create_file(dev, &dev_attr_side_stats);
	if (rc)
		return rc;
	side_nl = netlink_kernel_create(&init_net, SIDE_ROUTE, &cfg);
	if (!side_nl) {
		rc = -EADDRINUSE;
		goto remove_attr;
	}
	device_init_wakeup(dev, true);
	side_client = client;
	side_node.parent = dev;
	rc = misc_register(&side_node);
	if (!rc) {
		dev_info(dev, "Goodix hardware control ready, VFP confirmed\n");
		return 0;
	}
	side_client = NULL;
	device_init_wakeup(dev, false);
	netlink_kernel_release(side_nl);
remove_attr:
	device_remove_file(dev, &dev_attr_side_stats);
	return rc;
}

static void side_remove(struct i2c_client *client)
{
	misc_deregister(&side_node);
	device_remove_file(&client->dev, &dev_attr_side_stats);
	mutex_lock(&side_lock);
	side_end();
	side_client = NULL;
	mutex_unlock(&side_lock);
	netlink_kernel_release(side_nl);
	device_init_wakeup(&client->dev, false);
}

static const struct of_device_id side_ids[] = {
	{ .compatible = "xiaomi,chopin-goodix-controls" }, {}
};
MODULE_DEVICE_TABLE(of, side_ids);
static struct i2c_driver side_driver = {
	.probe = side_probe,
	.remove = side_remove,
	.driver = { .name = "chopin-goodix", .of_match_table = side_ids,
		    .suppress_bind_attrs = true },
};
module_i2c_driver(side_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin side fingerprint power, reset, clock and IRQ controls");
