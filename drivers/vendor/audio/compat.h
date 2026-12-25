/* SPDX-License-Identifier: GPL-2.0-only */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/delay.h>
#include <sound/soc.h>
#include <linux/pinctrl/consumer.h>
struct mtk_base_afe;
#include <linux/vmalloc.h>
#include <mt-plat/mtk_secure_api.h>
