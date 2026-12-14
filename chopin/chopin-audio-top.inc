// SPDX-License-Identifier: GPL-2.0-only
/* The MT6893 vendor DT shares the topckgen block with many unrelated devices.
 * Register only the audio muxes and dividers, preserving the documented IDs. */
static int chopin_top_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct clk_hw_onecell_data *data;
	void __iomem *base;
	int ret;

	if (!of_machine_is_compatible("mediatek,MT6893"))
		return -ENODEV;
	base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(base))
		return PTR_ERR(base);
	data = mtk_devm_alloc_clk_data(dev, CLK_TOP_APLL12_CK_DIV9 + 1);
	if (!data)
		return -ENOMEM;
	ret = mtk_clk_register_factors(top_divs, ARRAY_SIZE(top_divs), data);
	if (ret)
		return ret;
	ret = mtk_clk_register_muxes(dev, top_mtk_muxes, ARRAY_SIZE(top_mtk_muxes),
				     dev->of_node, &mt6893_clk_lock, data);
	if (ret)
		goto drop_factors;
	ret = mtk_clk_register_composites(dev, top_composites, ARRAY_SIZE(top_composites),
					  base, &mt6893_clk_lock, data);
	if (ret)
		goto drop_muxes;
	ret = mtk_clk_register_dividers(dev, top_adj_divs, ARRAY_SIZE(top_adj_divs),
					base, &mt6893_clk_lock, data);
	if (ret)
		goto drop_composites;
	ret = of_clk_add_hw_provider(dev->of_node, of_clk_hw_onecell_get, data);
	if (!ret)
		return 0;
	mtk_clk_unregister_dividers(top_adj_divs, ARRAY_SIZE(top_adj_divs), data);
drop_composites:
	mtk_clk_unregister_composites(top_composites, ARRAY_SIZE(top_composites), data);
drop_muxes:
	mtk_clk_unregister_muxes(top_mtk_muxes, ARRAY_SIZE(top_mtk_muxes), data);
drop_factors:
	mtk_clk_unregister_factors(top_divs, ARRAY_SIZE(top_divs), data);
	return ret;
}

static const struct of_device_id top_ids[] = {
	{ .compatible = "xiaomi,chopin-audio-mux" },
	{}
};
MODULE_DEVICE_TABLE(of, top_ids);

static struct platform_driver top_driver = {
	.probe = chopin_top_probe,
	.driver = {
		.name = "chopin-audio-mux",
		.of_match_table = top_ids,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(top_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Chopin audio-only mux and divider provider");
