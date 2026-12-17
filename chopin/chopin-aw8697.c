// SPDX-License-Identifier: GPL-2.0-only
// Chopin AW8697 full-strength X-axis LRA haptics (EV_FF + stock sysfs, boost drive, auto-recovery).
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>

#define AW_ID		0x00
#define AW_SYSST	0x01
#define AW_INT		0x02
#define AW_CTRL		0x04
#define AW_GO		0x05
#define AW_SEQ1		0x07
#define AW_SEQ2		0x08
#define AW_LOOP		0x0f
#define AW_DBGCTRL	0x20
#define AW_BASE		0x21
#define AW_DATCTRL	0x2b
#define AW_PWMPRC	0x2d
#define AW_PWM		0x2e
#define AW_LDOCTRL	0x2f
#define AW_BSTDBG1	0x31
#define AW_BSTDBG2	0x32
#define AW_BSTDBG3	0x33
#define AW_BSTCFG	0x34
#define AW_ANADBG	0x35
#define AW_ANACTRL	0x36
#define AW_CPDBG	0x37
#define AW_GAIN		0x39
#define AW_BST_VOL	0x3a
#define AW_BSTDBG6	0x3c
#define AW_PRLVL	0x3e
#define AW_PRTIME	0x3f
#define AW_RAM_ADDR	0x40
#define AW_RAM_DATA	0x42
#define AW_STATE	0x46
#define AW_BST_AUTO	0x47
#define AW_CONT_CTRL	0x48
#define AW_F_PRE_H	0x49
#define AW_F_PRE_L	0x4a
#define AW_TSET		0x4d
#define AW_TRIM_LRA	0x5b
#define AW_R_SPARE	0x5d
#define AW_SW_BRAKE	0x5e
#define AW_DETCTRL	0x5f

#define AW_HARD_FAULTS	(BIT(2) | BIT(1)) /* over-current / over-temp */
#define AW_DONE		BIT(0)
#define AW_WAVDAT_1X	BIT(6)	/* 24 kHz 1x RAM waveform playback (stock 4.14 0x43) */
#define AW_LOAD		BIT(5)
#define AW_BST_BOOST	BIT(1)	/* enable 8.0 V boost drive */
#define AW_IDLE		BIT(0)
#define AW_CTRL_STANDBY	(AW_WAVDAT_1X | AW_BST_BOOST | AW_IDLE) /* 0x43 */
#define AW_CTRL_BYPASS	(AW_WAVDAT_1X)				/* 0x40 */
#define AW_CTRL_BOOST	(AW_WAVDAT_1X | AW_BST_BOOST)		/* 0x42 */
#define AW_BST_RAM_EN	BIT(0)
#define AW_SLOTS	16
#define AW_WAVES	11
#define AW_SUSTAIN	11
#define AW_FW		"aw8697_haptic.bin"

struct chopin_effect {
	u16 duration;
	u16 level;
	u8 wave;
};

struct chopin_motor {
	struct i2c_client *client;
	struct gpio_desc *reset;
	struct delayed_work work;
	struct work_struct gain_work;
	struct mutex io_lock;
	spinlock_t lock;
	struct chopin_effect slots[AW_SLOTS];
	struct chopin_effect next;
	u16 gain;
	u16 samples[AW_WAVES];
	u8 *fw_copy;
	size_t fw_size;
	int current_id;
	unsigned int sequence;
	unsigned int playing;
	unsigned int left;
	u32 starts, completed, stopped, faults, recoveries;
	u16 sysfs_duration;
	u8 sysfs_index;
	u8 sysfs_gain;
	u8 standby;
	bool shutting_down;
};

static int aw_read(struct chopin_motor *m, u8 reg)
{
	return i2c_smbus_read_byte_data(m->client, reg);
}

static int aw_write(struct chopin_motor *m, u8 reg, u8 val)
{
	return i2c_smbus_write_byte_data(m->client, reg, val);
}

static int aw_address(struct chopin_motor *m, u8 reg, u16 base)
{
	int ret = aw_write(m, reg, base >> 8);

	return ret ?: aw_write(m, reg + 1, base & 0xff);
}

static int aw_apply_stock_tuning(struct chopin_motor *m)
{
	/* Stock 4.14 live AW8697 boost/brake/LRA tuning captured from chopin. */
	static const struct {
		u8 reg, val;
	} init_seq[] = {
		{ AW_DBGCTRL, 0xa4 },
		{ AW_DATCTRL, 0xe0 },
		{ AW_PWMPRC, 0x20 },
		{ AW_PWM, 0xc1 },	/* 24 kHz + stock clock */
		{ AW_LDOCTRL, 0x20 },
		{ AW_BSTDBG1, 0x30 },
		{ AW_BSTDBG2, 0xeb },
		{ AW_BSTDBG3, 0xd4 },
		{ AW_BSTCFG, 0x05 },	/* 3.5 A boost peak current */
		{ AW_ANADBG, 0x1e },
		{ AW_ANACTRL, 0x29 },
		{ AW_CPDBG, 0x18 },
		{ AW_BST_VOL, 0x5e },	/* stock 8.0 V boost */
		{ AW_BSTDBG6, 0x04 },
		{ AW_PRLVL, 0x3f },
		{ AW_PRTIME, 0x12 },
		{ AW_BST_AUTO, AW_BST_RAM_EN }, /* 0x01: auto-boost for RAM */
		{ AW_CONT_CTRL, 0x99 },
		{ AW_F_PRE_H, 0x08 },
		{ AW_F_PRE_L, 0xd6 },	/* 176.7 Hz LRA preset */
		{ AW_TSET, 0x1a },
		{ AW_TRIM_LRA, 0x0f },	/* stock calibrated LRA clock trim */
		{ AW_R_SPARE, 0x68 },
		{ AW_SW_BRAKE, 0x2c },
		{ AW_DETCTRL, 0x20 },
	};
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(init_seq); i++) {
		ret = aw_write(m, init_seq[i].reg, init_seq[i].val);
		if (ret)
			return ret;
	}
	return 0;
}

static int aw_load_buf(struct chopin_motor *m, const u8 *p, size_t size)
{
	u16 sum = 0, base, begin, end;
	int i, ret;

	if (size != 3622)
		return -EINVAL;
	for (i = 2; i < size; i++)
		sum += p[i];
	base = get_unaligned_be16(p + 2);
	if (sum != 0xe010 || get_unaligned_be16(p) != sum || base != 0x0800)
		return -EINVAL;
	end = base + AW_WAVES * 4;
	for (i = 0; i < AW_WAVES; i++) {
		begin = get_unaligned_be16(p + 5 + 4 * i);
		if (begin != end + 1)
			return -EINVAL;
		end = get_unaligned_be16(p + 7 + 4 * i);
		if (end < begin || end >= base + size - 4)
			return -EINVAL;
		m->samples[i] = end - begin + 1;
	}
	if (end + 1 != base + size - 4)
		return -EINVAL;

	ret = aw_write(m, AW_CTRL, AW_IDLE | AW_LOAD);
	if (!ret)
		ret = aw_address(m, AW_BASE, base);
	if (!ret)
		ret = aw_address(m, AW_RAM_ADDR, base);
	for (i = 4; !ret && i < size; i++)
		ret = aw_write(m, AW_RAM_DATA, p[i]);
	if (!ret)
		ret = aw_address(m, AW_RAM_ADDR, base);
	for (i = 4; !ret && i < size; i++) {
		int byte = aw_read(m, AW_RAM_DATA);

		if (byte != p[i])
			ret = byte < 0 ? byte : -EIO;
	}
	if (ret)
		return ret;
	ret = aw_write(m, AW_CTRL, AW_CTRL_STANDBY);
	if (ret)
		return ret;
	return aw_apply_stock_tuning(m);
}

static int aw_stop(struct chopin_motor *m)
{
	int ret = aw_write(m, AW_GO, 0);
	int i;

	if (ret)
		return ret;
	for (i = 0; i < 80; i++) {
		ret = aw_read(m, AW_STATE);
		if (ret < 0)
			return ret;
		if (!(ret & 15))
			break;
		usleep_range(500, 750);
	}
	/* Return to standby while keeping WAVDAT_1X + BST_BOOST configured (0x43). */
	return aw_write(m, AW_CTRL, AW_CTRL_STANDBY);
}

static int aw_recover(struct chopin_motor *m)
{
	int ret;

	gpiod_set_value_cansleep(m->reset, 1);
	usleep_range(2000, 2500);
	gpiod_set_value_cansleep(m->reset, 0);
	usleep_range(4000, 5000);
	ret = aw_read(m, AW_ID);
	if (ret != 0x97)
		return ret < 0 ? ret : -ENODEV;
	ret = aw_load_buf(m, m->fw_copy, m->fw_size);
	if (ret)
		return ret;
	ret = aw_stop(m);
	if (!ret)
		m->recoveries++;
	return ret;
}

static int aw_launch(struct chopin_motor *m, u8 wave, u8 repeats, u8 gain)
{
	int ret, latched, state, live;

	/* Full stock AW8697 gain range 0x01..0x80 with boost drive. */
	if (!wave || wave > AW_WAVES || repeats > 14 || !gain || gain > 0x80)
		return -EINVAL;
	ret = aw_write(m, AW_SEQ1, wave);
	if (!ret)
		ret = aw_write(m, AW_SEQ2, 0);
	if (!ret)
		ret = aw_write(m, AW_LOOP, repeats << 4);
	if (!ret)
		ret = aw_write(m, AW_GAIN, gain);
	/* Stock AW8697 RAM boost startup: bypass+active -> BST_AUTO -> boost+active. */
	if (!ret)
		ret = aw_write(m, AW_CTRL, AW_CTRL_BYPASS);
	if (!ret)
		ret = aw_write(m, AW_BST_AUTO, AW_BST_RAM_EN);
	if (!ret)
		ret = aw_write(m, AW_CTRL, AW_CTRL_BOOST);
	if (ret)
		return ret;
	latched = aw_read(m, AW_INT);
	if (latched < 0)
		return latched;
	usleep_range(2000, 2500);
	live = aw_read(m, AW_SYSST);
	if (live < 0)
		return live;
	if (live & AW_HARD_FAULTS) {
		dev_err(&m->client->dev, "hardware fault irq=%x live=%x\n", latched, live);
		return -EIO;
	}
	ret = aw_write(m, AW_GO, 1);
	if (ret)
		return ret;
	usleep_range(800, 1200);
	state = aw_read(m, AW_STATE);
	if (state < 0)
		return state;
	if (!m->starts)
		dev_info(&m->client->dev, "playback state=%x startup irq=%x live=%x gain=%#x\n",
			 state, latched, live, gain);
	return 0;
}

static int aw_upload(struct input_dev *input, struct ff_effect *effect, struct ff_effect *old)
{
	struct chopin_motor *m = input_get_drvdata(input);
	struct chopin_effect config;

	if (effect->id < 0 || effect->id >= AW_SLOTS || effect->replay.delay)
		return -EINVAL;
	if (effect->type == FF_CONSTANT) {
		config.wave = AW_SUSTAIN;
		config.duration = min_t(u16, effect->replay.length, 15000);
		config.level = clamp_t(int, effect->u.constant.level, 0, 0x7fff);
	} else if (effect->type == FF_PERIODIC && effect->u.periodic.waveform == FF_CUSTOM) {
		struct ff_periodic_effect *p = &effect->u.periodic;
		s16 data[3];

		if (p->custom_len != sizeof(data))
			return -EINVAL;
		if (copy_from_user(data, p->custom_data, sizeof(data)))
			return -EFAULT;
		if (data[0] < 0 || data[0] >= AW_WAVES - 1)
			return -EINVAL;
		config.wave = data[0] + 1;
		config.duration = DIV_ROUND_UP(m->samples[config.wave - 1], 24);
		config.level = clamp_t(int, p->magnitude, 0, 0x7fff);
		data[1] = 0;
		data[2] = config.duration;
		if (copy_to_user(p->custom_data, data, sizeof(data)))
			return -EFAULT;
	} else {
		return -EINVAL;
	}
	guard(spinlock_irqsave)(&m->lock);
	m->slots[effect->id] = config;
	/* Each uploaded effect carries its target amplitude; reset gain so a prior
	 * low-amplitude FF_GAIN tick cannot permanently clamp subsequent effects.
	 */
	m->gain = config.level;
	return 0;
}

static void aw_gain(struct input_dev *input, u16 gain)
{
	struct chopin_motor *m = input_get_drvdata(input);

	guard(spinlock_irqsave)(&m->lock);
	m->gain = min_t(u16, gain, 0x7fff);
	m->next.level = m->gain;
	if (!m->shutting_down)
		schedule_work(&m->gain_work);
}

static void aw_gain_apply(struct work_struct *work)
{
	struct chopin_motor *m = container_of(work, struct chopin_motor, gain_work);
	unsigned long flags;
	u16 level;
	u8 hw_gain;

	guard(mutex)(&m->io_lock);
	spin_lock_irqsave(&m->lock, flags);
	if (m->shutting_down) {
		spin_unlock_irqrestore(&m->lock, flags);
		return;
	}
	level = m->gain;
	spin_unlock_irqrestore(&m->lock, flags);
	hw_gain = clamp_t(u32, DIV_ROUND_UP((u32)level * 128U, 32767U), 1, 0x80);
	aw_write(m, AW_GAIN, hw_gain);
}

static int aw_play(struct input_dev *input, int id, int value)
{
	struct chopin_motor *m = input_get_drvdata(input);

	if (id < 0 || id >= AW_SLOTS || value < 0)
		return -EINVAL;
	guard(spinlock_irqsave)(&m->lock);
	if (m->shutting_down)
		return -EIO;
	if (!value && id != m->current_id)
		return 0;
	m->current_id = value ? id : -1;
	m->next = m->slots[id];
	m->next.level = m->gain;
	if (!value || !m->next.level)
		m->next.duration = 0;
	m->sequence++;
	mod_delayed_work(system_wq, &m->work, 0);
	return 0;
}

static void aw_run(struct work_struct *work)
{
	struct chopin_motor *m = container_of(to_delayed_work(work), struct chopin_motor, work);
	struct chopin_effect effect;
	unsigned long flags;
	unsigned int sequence, slice, cycles, samples;
	bool was_active;
	u8 hw_gain;
	int ret, status = 0;

	guard(mutex)(&m->io_lock);
	spin_lock_irqsave(&m->lock, flags);
	sequence = m->sequence;
	effect = m->next;
	was_active = !m->standby;
	if (m->shutting_down) {
		spin_unlock_irqrestore(&m->lock, flags);
		return;
	}
	spin_unlock_irqrestore(&m->lock, flags);
	if (was_active) {
		status = aw_read(m, AW_INT);
		ret = aw_stop(m);
		if (ret || status < 0 || (status & AW_HARD_FAULTS))
			goto recover;
		spin_lock_irqsave(&m->lock, flags);
		m->standby = 1;
		m->stopped++;
		if (status & AW_DONE)
			m->completed++;
		spin_unlock_irqrestore(&m->lock, flags);
	}
	if (m->playing != sequence) {
		m->left = effect.duration;
		m->playing = sequence;
	}
	if (!m->left)
		return;

	samples = m->samples[effect.wave - 1];
	cycles = clamp_t(unsigned int, DIV_ROUND_UP(m->left * 24, samples), 1, 15);
	if (effect.wave != AW_SUSTAIN)
		cycles = 1;
	slice = min(m->left, DIV_ROUND_UP(cycles * samples, 24));
	m->left -= slice;
	hw_gain = clamp_t(u32, DIV_ROUND_UP((u32)effect.level * 128U, 32767U), 1, 0x80);
	ret = aw_launch(m, effect.wave, cycles - 1, hw_gain);
	if (ret)
		goto recover;
	spin_lock_irqsave(&m->lock, flags);
	m->standby = 0;
	m->starts++;
	if (!m->shutting_down && sequence == m->sequence)
		mod_delayed_work(system_wq, &m->work, msecs_to_jiffies(slice));
	spin_unlock_irqrestore(&m->lock, flags);
	return;
recover:
	spin_lock_irqsave(&m->lock, flags);
	m->faults++;
	m->standby = 1;
	m->left = 0;
	spin_unlock_irqrestore(&m->lock, flags);
	dev_warn_ratelimited(&m->client->dev, "recovering motor ret=%d irq=%d\n", ret, status);
	if (aw_recover(m))
		dev_err_ratelimited(&m->client->dev, "motor recovery failed\n");
}

static ssize_t effects_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_motor *m = dev_get_drvdata(dev);

	guard(spinlock_irqsave)(&m->lock);
	return sysfs_emit(buf, "starts=%u done=%u stops=%u idle=%u faults=%u recoveries=%u\n",
			  m->starts, m->completed, m->stopped, m->standby, m->faults, m->recoveries);
}
static DEVICE_ATTR_RO(effects);

static ssize_t duration_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_motor *m = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", READ_ONCE(m->sysfs_duration));
}

static ssize_t duration_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct chopin_motor *m = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	WRITE_ONCE(m->sysfs_duration, min_t(unsigned int, val, 15000));
	return count;
}
static DEVICE_ATTR_RW(duration);

static ssize_t gain_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_motor *m = dev_get_drvdata(dev);

	return sysfs_emit(buf, "0x%02x\n", READ_ONCE(m->sysfs_gain));
}

static ssize_t gain_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	struct chopin_motor *m = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	WRITE_ONCE(m->sysfs_gain, clamp_t(unsigned int, val, 0x01, 0x80));
	return count;
}
static DEVICE_ATTR_RW(gain);

static ssize_t index_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_motor *m = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", READ_ONCE(m->sysfs_index));
}

static ssize_t index_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct chopin_motor *m = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val) || !val || val > AW_WAVES)
		return -EINVAL;
	WRITE_ONCE(m->sysfs_index, val);
	return count;
}
static DEVICE_ATTR_RW(index);

static ssize_t activate_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_motor *m = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", !READ_ONCE(m->standby));
}

static ssize_t activate_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct chopin_motor *m = dev_get_drvdata(dev);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;
	guard(spinlock_irqsave)(&m->lock);
	if (m->shutting_down)
		return -EIO;
	m->current_id = -1;
	m->next.wave = READ_ONCE(m->sysfs_index) ?: AW_SUSTAIN;
	m->next.duration = val ? (READ_ONCE(m->sysfs_duration) ?: 20) : 0;
	m->next.level = clamp_t(u32, ((u32)READ_ONCE(m->sysfs_gain) * 32767U) / 128U, 0, 0x7fff);
	m->sequence++;
	mod_delayed_work(system_wq, &m->work, 0);
	return count;
}
static DEVICE_ATTR_RW(activate);

static ssize_t f0_value_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "1767\n");
}
static DEVICE_ATTR_RO(f0_value);

static ssize_t reg_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_motor *m = dev_get_drvdata(dev);
	static const u8 regs[] = {
		AW_ID, AW_SYSST, AW_INT, AW_CTRL, AW_GO, AW_SEQ1, AW_PWM,
		AW_BSTCFG, AW_GAIN, AW_BST_VOL, AW_STATE, AW_BST_AUTO,
		AW_TRIM_LRA, AW_SW_BRAKE, AW_DETCTRL,
	};
	int i, n = 0;

	for (i = 0; i < ARRAY_SIZE(regs); i++)
		n += sysfs_emit_at(buf, n, "reg:0x%02x=0x%02x\n",
				   regs[i], aw_read(m, regs[i]) & 0xff);
	return n;
}
static DEVICE_ATTR_RO(reg);

static struct attribute *aw_attrs[] = {
	&dev_attr_effects.attr,
	&dev_attr_duration.attr,
	&dev_attr_gain.attr,
	&dev_attr_index.attr,
	&dev_attr_activate.attr,
	&dev_attr_f0_value.attr,
	&dev_attr_reg.attr,
	NULL,
};
static const struct attribute_group aw_group = { .attrs = aw_attrs };

static void aw_quiesce(void *data)
{
	struct chopin_motor *m = data;
	unsigned long flags;

	spin_lock_irqsave(&m->lock, flags);
	m->shutting_down = true;
	spin_unlock_irqrestore(&m->lock, flags);
	cancel_delayed_work_sync(&m->work);
	cancel_work_sync(&m->gain_work);
	gpiod_set_value_cansleep(m->reset, 1);
}

static int aw_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	const struct firmware *fw;
	struct chopin_motor *m;
	struct input_dev *input;
	int ret;

	if (client->addr != 0x5a || !i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_BYTE_DATA))
		return -EINVAL;
	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	i2c_set_clientdata(client, m);
	m->client = client;
	m->standby = 1;
	m->gain = 0x7fff;
	m->sysfs_gain = 0x80;
	m->sysfs_index = AW_SUSTAIN;
	m->sysfs_duration = 20;
	m->current_id = -1;
	mutex_init(&m->io_lock);
	spin_lock_init(&m->lock);
	INIT_DELAYED_WORK(&m->work, aw_run);
	INIT_WORK(&m->gain_work, aw_gain_apply);
	m->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(m->reset))
		return dev_err_probe(dev, PTR_ERR(m->reset), "reset GPIO\n");
	ret = devm_add_action_or_reset(dev, aw_quiesce, m);
	if (ret)
		return ret;
	usleep_range(2000, 2500);
	gpiod_set_value_cansleep(m->reset, 0);
	usleep_range(4000, 5000);
	ret = aw_read(m, AW_ID);
	if (ret != 0x97)
		return dev_err_probe(dev, ret < 0 ? ret : -ENODEV, "unexpected part %d\n", ret);
	ret = request_firmware_direct(&fw, AW_FW, dev);
	if (ret)
		return dev_err_probe(dev, ret, "local waveforms missing\n");
	m->fw_copy = devm_kmemdup(dev, fw->data, fw->size, GFP_KERNEL);
	m->fw_size = fw->size;
	release_firmware(fw);
	if (!m->fw_copy)
		return -ENOMEM;
	ret = aw_load_buf(m, m->fw_copy, m->fw_size);
	if (ret)
		return dev_err_probe(dev, ret, "waveform upload or readback\n");
	ret = aw_stop(m);
	if (ret)
		return dev_err_probe(dev, ret, "standby\n");

	input = devm_input_allocate_device(dev);
	if (!input)
		return -ENOMEM;
	input->name = "aw8697_haptic";
	input->id.bustype = BUS_I2C;
	input->id.product = 0x8697;
	input_set_drvdata(input, m);
	input_set_capability(input, EV_FF, FF_CONSTANT);
	input_set_capability(input, EV_FF, FF_GAIN);
	input_set_capability(input, EV_FF, FF_PERIODIC);
	input_set_capability(input, EV_FF, FF_CUSTOM);
	ret = input_ff_create(input, AW_SLOTS);
	if (ret)
		return ret;
	input->ff->upload = aw_upload;
	input->ff->playback = aw_play;
	input->ff->set_gain = aw_gain;
	ret = devm_device_add_group(dev, &aw_group);
	if (ret)
		return ret;
	return input_register_device(input);
}

static void aw_shutdown(struct i2c_client *client)
{
	aw_quiesce(i2c_get_clientdata(client));
}

static const struct of_device_id aw_of[] = {
	{ .compatible = "xiaomi,chopin-aw8697" },
	{}
};
MODULE_DEVICE_TABLE(of, aw_of);

static struct i2c_driver aw_driver = {
	.driver = {
		.name = "chopin-aw8697",
		.of_match_table = aw_of,
	},
	.probe = aw_probe,
	.shutdown = aw_shutdown,
};
module_i2c_driver(aw_driver);
MODULE_FIRMWARE(AW_FW);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin AW8697 full-strength RAM haptics");
