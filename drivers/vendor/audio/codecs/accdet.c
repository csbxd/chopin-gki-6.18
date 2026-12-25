// SPDX-License-Identifier: GPL-2.0-only
/* Chopin MT6359P, external EINT source is the Type-C analog switch.
 * Register sequence and key layout from MediaTek 4.14 mt6359/accdet.c.
 */
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/miscdevice.h>
#include <linux/notifier.h>
#include <linux/chopin_et7480.h>
#include "upmu_hw.h"
int chopin_audio_adc(struct regmap *map, unsigned int channel);

struct detector {
	struct regmap *map;
	struct device_node *sw;
	struct input_dev *input;
	struct notifier_block nb;
	struct mutex lock;
	struct miscdevice misc;
	u32 timing[15], levels[4];
	bool attached, mic;
	int key;
};

static atomic_t button = ATOMIC_INIT(0);

static long accdet_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	switch (cmd) {
	case _IO('A', 0): /* ACCDET_INIT */
	case _IO('A', 1): /* SET_CALL_STATE */
		return 0;
	case _IO('A', 2):
		return atomic_read(&button);
	default:
		return -ENOTTY;
	}
}

static const struct file_operations accdet_ops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = accdet_ioctl,
	.compat_ioctl = accdet_ioctl,
};

static void report(struct detector *d, bool present, bool mic, int key)
{
	if (key != d->key) {
		if (d->key)
			input_report_key(d->input, d->key, 0);
		if (key)
			input_report_key(d->input, key, 1);
		d->key = key;
		atomic_set(&button, !!key);
	}
	d->mic = mic;
	input_report_switch(d->input, SW_HEADPHONE_INSERT, present);
	input_report_switch(d->input, SW_MICROPHONE_INSERT, mic);
	input_sync(d->input);
}

static irqreturn_t detect_irq(int irq, void *arg)
{
	struct detector *d = arg;
	unsigned int state, pending;
	int mv, key = 0, ret;

	guard(mutex)(&d->lock);
	ret = regmap_read(d->map, PMIC_ACCDET_MEM_IN_ADDR, &state);
	regmap_set_bits(d->map, PMIC_ACCDET_IRQ_ADDR, BIT(PMIC_ACCDET_IRQ_CLR_SHIFT));
	regmap_read_poll_timeout(d->map, PMIC_ACCDET_IRQ_ADDR, pending,
				 !(pending & BIT(0)), 20, 2000);
	regmap_clear_bits(d->map, PMIC_ACCDET_IRQ_ADDR, BIT(PMIC_ACCDET_IRQ_CLR_SHIFT));
	if (ret || !d->attached)
		return IRQ_HANDLED;
	state = (state >> PMIC_ACCDET_MEM_IN_SHIFT) & PMIC_ACCDET_MEM_IN_MASK;
	if (state == 1) {
		report(d, true, true, 0);
	} else if (!state && !d->mic) {
		report(d, true, false, 0);
	} else if (!state) {
		mv = chopin_audio_adc(d->map, 5);
		if (mv >= 0 && mv < d->levels[3])
			key = mv < d->levels[1] ? KEY_MEDIA : mv < d->levels[2] ? 257 : 258;
		report(d, true, true, key);
	}
	return IRQ_HANDLED;
}

static int detect_change(struct notifier_block *nb, unsigned long plugged, void *arg)
{
	struct detector *d = container_of(nb, struct detector, nb);
	struct device *dev = arg;
	struct regmap *map = d->map;
	u32 *t = d->timing;
	const struct reg_sequence timing[] = {
		{ PMIC_ACCDET_PWM_WIDTH_ADDR, t[0] - 1 },
		{ PMIC_ACCDET_PWM_THRESH_ADDR, t[1] - 1 },
		{ PMIC_ACCDET_RISE_DELAY_ADDR, t[2] << 15 | t[3] },
		{ PMIC_ACCDET_DEBOUNCE0_ADDR, t[4] },
		{ PMIC_ACCDET_DEBOUNCE1_ADDR, t[5] },
		{ PMIC_ACCDET_DEBOUNCE3_ADDR, t[6] },
		{ PMIC_ACCDET_CONNECT_AUXADC_TIME_DIG_ADDR, t[7] },
	};
	int ret;

	if (dev->of_node != d->sw)
		return NOTIFY_DONE;
	guard(mutex)(&d->lock);
	if (!plugged) {
		d->attached = false;
		regmap_clear_bits(map, PMIC_ACCDET_SW_EN_ADDR, BIT(PMIC_ACCDET_SW_EN_SHIFT));
		report(d, false, false, 0);
		return NOTIFY_OK;
	}
	ret = regmap_set_bits(map, PMIC_RG_ACCDET_RST_ADDR, BIT(PMIC_RG_ACCDET_RST_SHIFT));
	if (!ret)
		ret = regmap_clear_bits(map, PMIC_RG_ACCDET_RST_ADDR, BIT(PMIC_RG_ACCDET_RST_SHIFT));
	if (!ret)
		ret = regmap_update_bits(map, PMIC_RG_AUDPWDBMICBIAS1_ADDR,
				(3 << PMIC_RG_AUDMICBIAS1HVEN_SHIFT) |
				(7 << PMIC_RG_AUDMICBIAS1VREF_SHIFT) |
				BIT(PMIC_RG_AUDMICBIAS1LOWPEN_SHIFT),
				(5 << PMIC_RG_AUDMICBIAS1VREF_SHIFT) |
				BIT(PMIC_RG_AUDMICBIAS1LOWPEN_SHIFT));
	if (!ret)
		ret = regmap_set_bits(map, PMIC_RG_AUDACCDETMICBIAS0PULLLOW_ADDR, 0x008f);
	if (!ret)
		ret = regmap_set_bits(map, PMIC_RG_ANALOGFDEN_ADDR, 3 << PMIC_RG_ANALOGFDEN_SHIFT);
	if (!ret)
		ret = regmap_set_bits(map, PMIC_ACCDET_SEQ_INIT_ADDR, BIT(PMIC_ACCDET_SEQ_INIT_SHIFT));
	usleep_range(2000, 2200);
	if (!ret)
		ret = regmap_clear_bits(map, PMIC_ACCDET_SEQ_INIT_ADDR, BIT(PMIC_ACCDET_SEQ_INIT_SHIFT));
	usleep_range(1000, 1200);
	if (!ret)
		ret = regmap_multi_reg_write(map, timing, ARRAY_SIZE(timing));
	if (!ret)
		ret = regmap_set_bits(map, PMIC_ACCDET_SW_EN_ADDR, BIT(PMIC_ACCDET_SW_EN_SHIFT));
	d->attached = !ret;
	if (ret)
		dev_err(dev, "ACCDET attach failed: %d\n", ret);
	return notifier_from_errno(ret);
}

static void detach(void *arg)
{
	struct detector *d = arg;

	chopin_et7480_unregister(&d->nb);
	misc_deregister(&d->misc);
	guard(mutex)(&d->lock);
	regmap_clear_bits(d->map, PMIC_ACCDET_SW_EN_ADDR, BIT(PMIC_ACCDET_SW_EN_SHIFT));
	atomic_set(&button, 0);
}

static void of_node_put_void(void *node)
{
	of_node_put(node);
}

static int detector_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6397_chip *chip = dev_get_drvdata(dev->parent);
	struct device_node *np __free(device_node) =
		of_parse_phandle(dev->of_node, "mediatek,settings", 0);
	struct detector *d;
	int irq, ret;
	u32 mode, bias;

	if (!chip || !chip->regmap || !np)
		return -ENODEV;
	d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	d->map = chip->regmap;
	mutex_init(&d->lock);
	d->sw = of_parse_phandle(dev->of_node, "et7480-i2c-handle", 0);
	if (!d->sw)
		return -EINVAL;
	ret = devm_add_action_or_reset(dev, of_node_put_void, d->sw);
	if (ret)
		return ret;
	if (of_property_read_u32_array(np, "headset-mode-setting", d->timing, 15) ||
	    of_property_read_u32_array(np, "headset-three-key-threshold", d->levels, 4) ||
	    of_property_read_u32(np, "accdet-mic-mode", &mode) || mode != 2 ||
	    of_property_read_u32(np, "accdet-mic-vol", &bias) || bias != 5)
		return -EINVAL;
	d->input = devm_input_allocate_device(dev);
	if (!d->input)
		return -ENOMEM;
	d->input->name = "ACCDET";
	input_set_capability(d->input, EV_SW, SW_HEADPHONE_INSERT);
	input_set_capability(d->input, EV_SW, SW_MICROPHONE_INSERT);
	input_set_capability(d->input, EV_KEY, KEY_MEDIA);
	input_set_capability(d->input, EV_KEY, 257);
	input_set_capability(d->input, EV_KEY, 258);
	ret = input_register_device(d->input);
	if (ret)
		return ret;
	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	ret = devm_request_threaded_irq(dev, irq, NULL, detect_irq, IRQF_ONESHOT, "accdet", d);
	if (ret)
		return ret;
	d->misc = (struct miscdevice) {
		.minor = MISC_DYNAMIC_MINOR, .name = "accdet", .parent = dev, .fops = &accdet_ops,
	};
	ret = misc_register(&d->misc);
	if (ret)
		return ret;
	d->nb.notifier_call = detect_change;
	ret = chopin_et7480_register(&d->nb);
	if (ret) {
		misc_deregister(&d->misc);
		return ret;
	}
	return devm_add_action_or_reset(dev, detach, d);
}

struct platform_driver chopin_accdet_driver = {
	.driver = { .name = "mt6359-accdet" },
	.probe = detector_probe,
};
