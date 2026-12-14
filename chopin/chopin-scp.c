// SPDX-License-Identifier: GPL-2.0-only
// K10A sensor co-processor. Observe the bootloader handoff on demand.
#include <linux/capability.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>

#define SCP_TCM_BYTES	0x180000
#define SCP_DRAM		0x9fa00000
#define SCP_SHARED	0x8f000000
#define SCP_BYTES	0x500000
#define CORE_RESET	0x00
#define CORE_RESV	0x44
#define CORE_SIZE	0x48
#define CORE_REBOOT	0x54
#define CORE_STATUS	0x70
#define CORE_PC		0x80

struct scp_k10a {
	struct device *dev;
	void __iomem *clk, *core[2], *tcm;
	struct mutex lock;
	bool image_reserved, share_reserved;
};

static bool scp_reserved(const char *name, phys_addr_t base)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, name);
	struct reserved_mem *region;
	struct resource res;
	bool match = false;

	if (!np)
		return false;
	if (!of_property_read_bool(np, "no-map"))
		goto done;
	region = of_reserved_mem_lookup(np);
	if (region)
		match = region->base == base && region->size == SCP_BYTES;
	else if (!of_address_to_resource(np, 0, &res))
		match = res.start == base && resource_size(&res) == SCP_BYTES;
done:
	of_node_put(np);
	return match;
}

static void __iomem *scp_window(struct platform_device *pdev, const char *name,
			       resource_size_t start, size_t size)
{
	struct resource *res = platform_get_resource_byname(pdev, IORESOURCE_MEM, name);

	if (!res || res->start != start || resource_size(res) != size)
		return ERR_PTR(-EINVAL);
	return devm_ioremap_resource(&pdev->dev, res);
}

static ssize_t handoff_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct scp_k10a *s = dev_get_drvdata(dev);
	u32 pd0, pd1, tail, l1, pc0, pc1, info[8];
	int n, i;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	guard(mutex)(&s->lock);
	n = sysfs_emit(buf, "image_reserved=%d share_reserved=%d\n",
		       s->image_reserved, s->share_reserved);
	if (!s->image_reserved || !s->share_reserved)
		return n;
	pd0 = readl(s->clk + 0x80);
	pd1 = readl(s->clk + 0x84);
	l1 = readl(s->clk + 0x2c);
	tail = readl(s->clk + 0x94);
	n += sysfs_emit_at(buf, n, "mux=%x enable=%x safe=%x pd0=%x pd1=%x l1=%x tail=%x\n",
			   readl(s->clk), readl(s->clk + 4), readl(s->clk + 8),
			   pd0, pd1, l1, tail);
	pc0 = readl(s->core[0] + CORE_PC);
	pc1 = readl(s->core[1] + CORE_PC);
	usleep_range(2800, 3400);
	n += sysfs_emit_at(buf, n, "reset=%x,%x status=%x,%x pc_changed=%d,%d reboot=%x\n",
			   readl(s->core[0] + CORE_RESET), readl(s->core[1] + CORE_RESET),
			   readl(s->core[0] + CORE_STATUS), readl(s->core[1] + CORE_STATUS),
			   pc0 != readl(s->core[0] + CORE_PC),
			   pc1 != readl(s->core[1] + CORE_PC), readl(s->core[0] + CORE_REBOOT));
	n += sysfs_emit_at(buf, n, "shared_window=%d size=%x\n",
			   readl(s->core[0] + CORE_RESV) == SCP_SHARED,
			   readl(s->core[0] + CORE_SIZE));
	/* Only the loader's region table, never code, payloads or task pointers. */
	if (pd0 & BIT(0))
		return n;
	for (i = 0; i < ARRAY_SIZE(info); ++i)
		info[i] = readl(s->tcm + 4 + i * 4);
	n += sysfs_emit_at(buf, n,
			   "loader=%x/%x firmware=%x/%x pool=%x/%x backup=%x abi=%x\n",
			   info[0], info[1], info[2], info[3], info[4], info[5], info[6], info[7]);
	return n;
}
static DEVICE_ATTR_ADMIN_RO(handoff);

static int scp_k10a_probe(struct platform_device *pdev)
{
	struct scp_k10a *s;
	struct device *dev = &pdev->dev;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->dev = dev;
	mutex_init(&s->lock);
	s->image_reserved = scp_reserved("mediatek,SCP-reserved", SCP_DRAM);
	s->share_reserved = scp_reserved("mediatek,reserve-memory-scp_share", SCP_SHARED);
	s->clk = scp_window(pdev, "scp_clkreg", 0x10721000, SZ_4K);
	if (IS_ERR(s->clk))
		return dev_err_probe(dev, PTR_ERR(s->clk), "SCP clocks\n");
	s->core[0] = scp_window(pdev, "scp_cfgreg_core0", 0x10730000, SZ_4K);
	if (IS_ERR(s->core[0]))
		return dev_err_probe(dev, PTR_ERR(s->core[0]), "SCP core0\n");
	s->core[1] = scp_window(pdev, "scp_cfgreg_core1", 0x10740000, SZ_4K);
	if (IS_ERR(s->core[1]))
		return dev_err_probe(dev, PTR_ERR(s->core[1]), "SCP core1\n");
	s->tcm = scp_window(pdev, "scp_sram_base", 0x10500000, SCP_TCM_BYTES);
	if (IS_ERR(s->tcm))
		return dev_err_probe(dev, PTR_ERR(s->tcm), "SCP TCM\n");
	platform_set_drvdata(pdev, s);
	return device_create_file(dev, &dev_attr_handoff);
}

static void scp_k10a_remove(struct platform_device *pdev)
{
	device_remove_file(&pdev->dev, &dev_attr_handoff);
}

static const struct of_device_id scp_k10a_of[] = {
	{ .compatible = "xiaomi,chopin-scp" },
	{}
};
MODULE_DEVICE_TABLE(of, scp_k10a_of);

static struct platform_driver scp_k10a_driver = {
	.probe = scp_k10a_probe,
	.remove = scp_k10a_remove,
	.driver = {
		.name = "chopin-scp",
		.of_match_table = scp_k10a_of,
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(scp_k10a_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("K10A SCP handoff audit");
