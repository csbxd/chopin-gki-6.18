// SPDX-License-Identifier: GPL-2.0-only
// MT6893 keypad scanner. The PMIC driver owns the power key separately.
// Register layout from Xiaomi mt6893 and MT6891-Mainline mtk-kpd.
#include <linux/delay.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#define KP_MEM1 0x04
#define KP_DEBOUNCE 0x18
#define KP_EN 0x24

struct chopin_keypad {
	void __iomem *base;
	struct input_dev *input;
};

static irqreturn_t sample_keys(int irq, void *ptr)
{
	struct chopin_keypad *kp = ptr;
	u16 state = readw(kp->base + KP_MEM1);
	int i;

	/* Reading all five registers acknowledges the scanner. Report only
	 * the two matrix positions actually wired on this board. */
	for (i = 1; i < 5; i++)
		readw(kp->base + KP_MEM1 + 4 * i);
	input_report_key(kp->input, KEY_VOLUMEUP, !(state & BIT(0)));
	input_report_key(kp->input, KEY_VOLUMEDOWN, !(state & BIT(1)));
	input_sync(kp->input);
	return IRQ_HANDLED;
}

static int keypad_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct chopin_keypad *kp;
	struct resource *res;
	u32 map[2], debounce;
	int irq, ret;

	if (!of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(np, "xiaomi,chopin-volume-keys") ||
	    of_property_read_u32_array(np, "mediatek,kpd-hw-init-map", map, 2) ||
	    map[0] != KEY_VOLUMEUP || map[1] != KEY_VOLUMEDOWN ||
	    of_property_read_u32(np, "mediatek,kpd-key-debounce", &debounce) ||
	    debounce != 0x400)
		return -ENODEV;
	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	kp = devm_kzalloc(dev, sizeof(*kp), GFP_KERNEL);
	if (!kp)
		return -ENOMEM;
	kp->base = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	if (IS_ERR(kp->base))
		return PTR_ERR(kp->base);
	if (res->start != 0x10010000 || resource_size(res) != 0x1000)
		return -EINVAL;

	kp->input = devm_input_allocate_device(dev);
	if (!kp->input)
		return -ENOMEM;
	kp->input->name = "mtk-kpd";
	kp->input->phys = "chopin-keypad/input0";
	kp->input->id.bustype = BUS_HOST;
	input_set_capability(kp->input, EV_KEY, KEY_VOLUMEUP);
	input_set_capability(kp->input, EV_KEY, KEY_VOLUMEDOWN);
	ret = input_register_device(kp->input);
	if (ret)
		return ret;

	writew(debounce, kp->base + KP_DEBOUNCE);
	writew(1, kp->base + KP_EN);
	readw(kp->base + KP_EN);
	msleep(50);
	ret = devm_request_irq(dev, irq, sample_keys, IRQF_TRIGGER_RISING,
			       dev_name(dev), kp);
	if (ret)
		return ret;
	sample_keys(irq, kp);
	dev_info(dev, "volume key matrix active\n");
	return 0;
}

static const struct of_device_id keypad_ids[] = {
	{ .compatible = "xiaomi,chopin-keypad" },
	{}
};
MODULE_DEVICE_TABLE(of, keypad_ids);

static struct platform_driver chopin_keypad_driver = {
	.probe = keypad_probe,
	.driver = {
		.name = "chopin-keypad",
		.of_match_table = keypad_ids,
	},
};
module_platform_driver(chopin_keypad_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin volume keys");
