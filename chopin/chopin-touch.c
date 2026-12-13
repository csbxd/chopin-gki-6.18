// SPDX-License-Identifier: GPL-2.0-only
// NT36672C SPI diagnostics for the CSOT K10A panel. Only change the page latch.
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/spi/spi.h>

struct chopin_touch {
	struct spi_device *spi;
	u8 tx[68] __aligned(4);
	u8 rx[68] __aligned(4);
};

static int nvt_page(struct chopin_touch *ts, u32 addr)
{
	ts->tx[0] = 0xff;
	ts->tx[1] = addr >> 15;
	ts->tx[2] = addr >> 7;
	return spi_write(ts->spi, ts->tx, 3);
}

static int nvt_read(struct chopin_touch *ts, u32 addr, u8 *out, size_t len)
{
	struct spi_transfer xfer = {
		.tx_buf = ts->tx, .rx_buf = ts->rx, .len = len + 2,
	};
	int ret;

	if (!len || len > sizeof(ts->tx) - 2)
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

static int chopin_ts_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct chopin_touch *ts;
	u8 id[6], state, info[8];
	int ret, i;

	if (!of_property_read_bool(spi->controller->dev.of_node, "xiaomi,chopin-touch-spi"))
		return -ENODEV;
	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;
	ts->spi = spi;
	for (i = 0; i < 3; i++) {
		msleep(40);
		ret = nvt_read(ts, 0x3f004, id, sizeof(id));
		if (!ret)
			ret = nvt_read(ts, 0x22d60, &state, 1);
		if (!ret)
			ret = nvt_read(ts, 0x22d78, info, sizeof(info));
		if (ret)
			return dev_err_probe(dev, ret, "chopin-ts SPI read failed\n");
		dev_info(dev, "chopin-ts trim=%02x:%02x%02x%02x state=%02x fw=%02x/%02x grid=%ux%u\n",
			 id[0], id[3], id[4], id[5], state, info[0], info[1], info[2], info[3]);
	}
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
		.of_match_table = chopin_ts_of,
	},
	.id_table = chopin_ts_ids,
	.probe = chopin_ts_probe,
};
module_spi_driver(chopin_ts_driver);
MODULE_LICENSE("GPL");
