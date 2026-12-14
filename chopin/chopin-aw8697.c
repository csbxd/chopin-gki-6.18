// SPDX-License-Identifier: GPL-2.0-only
// K10A force feedback. Play only the bounded on-device RAM waveforms.
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/module.h>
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
#define AW_BASE		0x21
#define AW_PWM		0x2e
#define AW_GAIN		0x39
#define AW_RAM_ADDR	0x40
#define AW_RAM_DATA	0x42
#define AW_STATE	0x46
#define AW_FAULTS	(BIT(7) | BIT(6) | BIT(5) | BIT(2) | BIT(1))
#define AW_DONE		BIT(0)
#define AW_LOAD		BIT(5)
#define AW_IDLE		BIT(0)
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
	spinlock_t lock;
	struct chopin_effect slots[AW_SLOTS];
	struct chopin_effect next;
	u16 gain;
	u16 samples[AW_WAVES];
	int current_id;
	unsigned int sequence;
	unsigned int playing;
	unsigned int left;
	u32 starts, completed, stopped, faults;
	u8 standby;
	bool disabled;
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

static int aw_load(struct chopin_motor *m, const struct firmware *fw)
{
	const u8 *p = fw->data;
	u16 sum = 0, base, begin, end;
	int i, ret;

	if (fw->size != 3622)
		return -EINVAL;
	for (i = 2; i < fw->size; i++)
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
		if (end < begin || end >= base + fw->size - 4)
			return -EINVAL;
		m->samples[i] = end - begin + 1;
	}
	if (end + 1 != base + fw->size - 4)
		return -EINVAL;

	ret = aw_write(m, AW_CTRL, AW_IDLE | AW_LOAD);
	if (!ret)
		ret = aw_address(m, AW_BASE, base);
	if (!ret)
		ret = aw_address(m, AW_RAM_ADDR, base);
	for (i = 4; !ret && i < fw->size; i++)
		ret = aw_write(m, AW_RAM_DATA, p[i]);
	if (!ret)
		ret = aw_address(m, AW_RAM_ADDR, base);
	for (i = 4; !ret && i < fw->size; i++) {
		int byte = aw_read(m, AW_RAM_DATA);

		if (byte != p[i])
			ret = byte < 0 ? byte : -EIO;
	}
	if (ret)
		return ret;
	ret = aw_write(m, AW_CTRL, AW_IDLE);
	if (ret)
		return ret;
	ret = aw_read(m, AW_PWM);
	if (ret < 0)
		return ret;
	return aw_write(m, AW_PWM, (ret & ~GENMASK(6, 5)) | BIT(6)); /* 24 kHz */
}

static int aw_stop(struct chopin_motor *m)
{
	int ret = aw_write(m, AW_GO, 0);
	int i;

	if (ret)
		return ret;
	for (i = 0; i < 20; i++) {
		ret = aw_read(m, AW_STATE);
		if (ret < 0)
			return ret;
		if (!(ret & 15))
			break;
		usleep_range(500, 800);
	}
	if (ret & 15)
		return -ETIMEDOUT;
	return aw_write(m, AW_CTRL, AW_IDLE);
}

static int aw_launch(struct chopin_motor *m, u8 wave, u8 repeats, u8 gain)
{
	int ret, latched, state, live;

	/* Only finite sequences, normal RAM play and boost bypass. */
	if (!wave || wave > AW_WAVES || repeats > 14 || !gain || gain > 0x40)
		return -EINVAL;
	ret = aw_write(m, AW_SEQ1, wave);
	if (!ret)
		ret = aw_write(m, AW_SEQ2, 0);
	if (!ret)
		ret = aw_write(m, AW_LOOP, repeats << 4);
	if (!ret)
		ret = aw_write(m, AW_GAIN, gain);
	if (!ret)
		ret = aw_write(m, AW_CTRL, 0);
	if (ret)
		return ret;
	/* The standby to active transition latches a supply event. Read the
	 * event register once as the vendor sequence does, then check live
	 * voltage, thermal and current status before requesting any drive.
	 */
	latched = aw_read(m, AW_INT);
	if (latched < 0)
		return latched;
	usleep_range(1500, 2000);
	live = aw_read(m, AW_SYSST);
	if (live < 0)
		return live;
	if ((live & AW_FAULTS) || (latched & (AW_FAULTS & ~BIT(5)))) {
		dev_err(&m->client->dev, "not ready irq=%x live=%x\n", latched, live);
		return -EIO;
	}
	ret = aw_write(m, AW_GO, 1);
	if (ret)
		return ret;
	usleep_range(1000, 1400);
	state = aw_read(m, AW_STATE);
	if (state < 0)
		return state;
	if (!(state & 15)) {
		dev_err(&m->client->dev, "no playback state=%x go=%x irq=%x live=%x\n",
			state, aw_read(m, AW_GO), aw_read(m, AW_INT), aw_read(m, AW_SYSST));
		return -EIO;
	}
	if (!m->starts)
		dev_info(&m->client->dev, "playback state=%x startup irq=%x live=%x\n",
			 state, latched, live);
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
		/* The shipped QTI HAL passes three signed 16-bit values in bytes.
		 * Return seconds and milliseconds inline. Never retain the pointer.
		 */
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
	return 0;
}

static void aw_gain(struct input_dev *input, u16 gain)
{
	struct chopin_motor *m = input_get_drvdata(input);

	guard(spinlock_irqsave)(&m->lock);
	m->gain = min_t(u16, gain, 0x7fff);
}

static int aw_play(struct input_dev *input, int id, int value)
{
	struct chopin_motor *m = input_get_drvdata(input);

	if (id < 0 || id >= AW_SLOTS || value < 0)
		return -EINVAL;
	guard(spinlock_irqsave)(&m->lock);
	if (m->disabled)
		return -EIO;
	if (!value && id != m->current_id)
		return 0;
	m->current_id = value ? id : -1;
	m->next = m->slots[id];
	m->next.level = min(m->next.level, m->gain);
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
	int ret, status = 0;

	spin_lock_irqsave(&m->lock, flags);
	sequence = m->sequence;
	effect = m->next;
	was_active = !m->standby;
	if (m->disabled) {
		spin_unlock_irqrestore(&m->lock, flags);
		return;
	}
	spin_unlock_irqrestore(&m->lock, flags);
	if (was_active) {
		status = aw_read(m, AW_INT);
		ret = aw_stop(m);
		if (ret || status < 0 || status & AW_FAULTS)
			goto fault;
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
	ret = aw_launch(m, effect.wave, cycles - 1, DIV_ROUND_UP(effect.level * 64, 32767));
	if (ret)
		goto fault;
	spin_lock_irqsave(&m->lock, flags);
	m->standby = 0;
	m->starts++;
	if (!m->disabled && sequence == m->sequence)
		mod_delayed_work(system_wq, &m->work, msecs_to_jiffies(slice));
	spin_unlock_irqrestore(&m->lock, flags);
	return;
fault:
	/* A failed transfer must not leave a later effect armed. */
	gpiod_set_value_cansleep(m->reset, 1);
	spin_lock_irqsave(&m->lock, flags);
	m->faults++;
	m->disabled = true;
	spin_unlock_irqrestore(&m->lock, flags);
	dev_err(&m->client->dev, "motor held in reset ret=%d irq=%d\n", ret, status);
}

static ssize_t effects_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chopin_motor *m = dev_get_drvdata(dev);

	guard(spinlock_irqsave)(&m->lock);
	return sysfs_emit(buf, "starts=%u done=%u stops=%u idle=%u faults=%u\n",
			  m->starts, m->completed, m->stopped, m->standby, m->faults);
}
static DEVICE_ATTR_RO(effects);
static struct attribute *aw_attrs[] = {
	&dev_attr_effects.attr, NULL,
};
static const struct attribute_group aw_group = { .attrs = aw_attrs };

static void aw_quiesce(void *data)
{
	struct chopin_motor *m = data;
	unsigned long flags;

	spin_lock_irqsave(&m->lock, flags);
	m->disabled = true;
	spin_unlock_irqrestore(&m->lock, flags);
	cancel_delayed_work_sync(&m->work);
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
	m->current_id = -1;
	spin_lock_init(&m->lock);
	INIT_DELAYED_WORK(&m->work, aw_run);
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
	ret = aw_load(m, fw);
	release_firmware(fw);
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
MODULE_DESCRIPTION("Chopin AW8697 bounded RAM haptics");
