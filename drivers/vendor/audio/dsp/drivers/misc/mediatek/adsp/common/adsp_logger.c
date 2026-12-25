/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2019 MediaTek Inc.
 */

#include <linux/uaccess.h>      /* needed by copy_to_user */
#include <linux/vmalloc.h>      /* needed by vmalloc */
#include <linux/slab.h>
#include <linux/poll.h>         /* needed by poll */
#include <linux/mutex.h>
#include <linux/io.h>
#include "adsp_platform.h"
#include "adsp_platform_driver.h"
#include "adsp_core.h"
#include "adsp_logger.h"

#define PLT_LOG_ENABLE              0x504C5402 /* magic */
#define MINIMUM_LOG_BUF_SIZE        0x10000 /* 64k */

unsigned int adsp_log_poll(struct log_ctrl_s *ctrl)
{
	void *addr;
	struct buffer_info_s *buf_info;
	unsigned int r_pos, w_pos;

	if (!ctrl || !ctrl->inited || !ctrl->dram_addr)
		return 0;

	addr = ctrl->dram_addr;
	buf_info = (struct buffer_info_s *)(addr + ctrl->info_ofs);
	memcpy_fromio(&r_pos, &buf_info->r_pos, sizeof(r_pos));
	memcpy_fromio(&w_pos, &buf_info->w_pos, sizeof(w_pos));

	if (r_pos != w_pos)
		return POLLIN | POLLRDNORM;

	return 0;
}

ssize_t adsp_log_read(struct log_ctrl_s *ctrl, char __user *userbuf, size_t len)
{
	unsigned int w_pos, r_pos, datalen = 0;
	unsigned int data_len[2];
	void *addr;
	void *tmp_area;
	struct buffer_info_s *buf_info;

	if (!ctrl || !ctrl->inited || !ctrl->dram_addr)
		return 0;

	addr = ctrl->dram_addr;
	buf_info = (struct buffer_info_s *)(addr + ctrl->info_ofs);

	mutex_lock(&ctrl->lock);

	memcpy_fromio(&r_pos, &buf_info->r_pos, sizeof(r_pos));
	memcpy_fromio(&w_pos, &buf_info->w_pos, sizeof(w_pos));

	if (r_pos == w_pos)
		goto error;

	if (r_pos > w_pos) {
		data_len[0] = ctrl->buff_size - r_pos;
		data_len[1] = w_pos;
	} else {
		data_len[0] = w_pos - r_pos;
		data_len[1] = 0;
	}

	if (data_len[0] > len) {
		data_len[0] = len;
		data_len[1] = 0;
	} else if ((data_len[0] + data_len[1]) > len) {
		data_len[1] = len - data_len[0];
	}

	datalen = data_len[0] + data_len[1];
	tmp_area = vmalloc(datalen);
	if (!tmp_area) {
		datalen = 0;
		goto error;
	}

	memcpy_fromio(tmp_area, addr + ctrl->buff_ofs + r_pos, data_len[0]);
	if (data_len[1])
		memcpy_fromio(tmp_area + data_len[0],
			      addr + ctrl->buff_ofs, data_len[1]);

	if (copy_to_user(userbuf, tmp_area, datalen)) {
		pr_debug("copy to user buf failed..!!\n");
		datalen = -EFAULT;
		vfree(tmp_area);
		goto error;
	}
	vfree(tmp_area);

	r_pos += datalen;
	if (r_pos >= ctrl->buff_size)
		r_pos -= ctrl->buff_size;

	memcpy_toio(&buf_info->r_pos, &r_pos, sizeof(r_pos));
error:
	mutex_unlock(&ctrl->lock);
	return datalen;
}

ssize_t adsp_log_enable(struct log_ctrl_s *ctrl, int cid, u32 enable)
{
	int ret = 0;

	if (!ctrl)
		return 0;

	mutex_lock(&ctrl->lock);
	if (ctrl->inited) {
		enable = (enable) ? 1 : 0;

		_adsp_register_feature(cid, ADSP_LOGGER_FEATURE_ID, 0);

		ret = adsp_push_message(ADSP_IPI_LOGGER_ENABLE, &enable,
				    sizeof(enable), 20, cid);

		_adsp_deregister_feature(cid, ADSP_LOGGER_FEATURE_ID, 0);

		if (ret != ADSP_IPI_DONE) {
			pr_err("%s(), logger enable fail ret=%d\n",
			       __func__, ret);
			goto error;
		}

		ctrl->enable = enable;
		writel(enable, &ctrl->dram->enable);
	}
error:
	mutex_unlock(&ctrl->lock);
	return 0;
}

static void adsp_logger_init_handler(int id, void *data, unsigned int len)
{
	unsigned int *ptr = (unsigned int *)data;
	unsigned int delay = 0;

	struct adsp_priv *pdata = get_adsp_core_by_id(*ptr);

	if (!pdata || !pdata->log_ctrl) {
		pr_info("%s, pdata is NULL\n", __func__);
		return;
	}
	if (len > sizeof(unsigned int)) {
		delay = msecs_to_jiffies(100);
		pr_info("%s, resync fail msg, id(%u), addr(0x%x), size(0x%x), check:[0x%x, 0x%x, 0x%x, 0x%x, 0x%x]\n",
			__func__,
			*(ptr + 0), *(ptr + 1),
			*(ptr + 2), *(ptr + 3),
			*(ptr + 4), *(ptr + 5),
			*(ptr + 6), *(ptr + 7));
	}

	/* send work to initialize logger */
	schedule_delayed_work(&pdata->log_ctrl->work, delay);
}

struct log_ctrl_s *adsp_logger_init(int mem_id)
{
	int last_ofs;
	void *addr = adsp_get_reserve_mem_virt(mem_id);
	size_t size = adsp_get_reserve_mem_size(mem_id);
	struct adsp_log_dram_ctrl __iomem *dram = (struct adsp_log_dram_ctrl __iomem *)addr;
	struct log_ctrl_s *ctrl;
	struct buffer_info_s *buf_info;
	unsigned int zero = 0;

	if (!addr || size < MINIMUM_LOG_BUF_SIZE) {
		pr_info("%s(), failed addr=%p, size=%zu\n", __func__,
			addr, size);
		return NULL;
	}
	ctrl = kzalloc(sizeof(*ctrl), GFP_KERNEL);
	if (!ctrl)
		return NULL;

	memset_io(addr, 0, size);

	/* init dram ctrl table */
	last_ofs = 0;

	ctrl->dram_addr = addr;
	ctrl->dram = dram;
	ctrl->base = PLT_LOG_ENABLE; /* magic */
	ctrl->enable = 0;
	ctrl->size = 6 * sizeof(unsigned int);
	last_ofs += ALIGN(sizeof(struct adsp_log_dram_ctrl), 128);

	ctrl->info_ofs = last_ofs;
	buf_info = (struct buffer_info_s *)(addr + ctrl->info_ofs);
	memcpy_toio(&buf_info->r_pos, &zero, sizeof(zero));
	memcpy_toio(&buf_info->w_pos, &zero, sizeof(zero));
	last_ofs += sizeof(struct buffer_info_s);
	last_ofs = ALIGN(last_ofs, 128);

	ctrl->buff_ofs = last_ofs;
	ctrl->buff_size = size - last_ofs;

	writel(ctrl->base, &dram->base);
	writel(ctrl->size, &dram->size);
	writel(ctrl->enable, &dram->enable);
	writel(ctrl->info_ofs, &dram->info_ofs);
	writel(ctrl->buff_ofs, &dram->buff_ofs);
	writel(ctrl->buff_size, &dram->buff_size);

	/* register logger init IPI */
	adsp_ipi_registration(ADSP_IPI_LOGGER_INIT, adsp_logger_init_handler,
			      "logger_init");

	/* init ap use struct in normal cacheable RAM */
	mutex_init(&ctrl->lock);
	ctrl->inited = true;

	pr_debug("%s, init done, check:[0x%x, 0x%x, 0x%x, 0x%x]", __func__,
		 ctrl->base, ctrl->size, ctrl->info_ofs, ctrl->buff_ofs);

	return ctrl;
}

ssize_t adsp_dump_log_state(struct log_ctrl_s *ctrl, char *buf, int size)
{
	int n = 0;
	unsigned int w_pos, r_pos;
	struct buffer_info_s *info;

	if (!ctrl || !ctrl->dram_addr)
		return 0;

	info = (struct buffer_info_s *)(ctrl->dram_addr + ctrl->info_ofs);

	n +=  scnprintf(buf + n, size - n, "log_control\n");
	n +=  scnprintf(buf + n, size - n, "base:%X, size: %u\n",
			ctrl->base, ctrl->size);
	n +=  scnprintf(buf + n, size - n, "init:%u, enable:%u\n",
			ctrl->inited, ctrl->enable);
	n +=  scnprintf(buf + n, size - n, "\nbuffer_info\n");
	n +=  scnprintf(buf + n, size - n,
			"info_ofs:%u, buff_ofs:%u, buff_size:%u\n",
			ctrl->info_ofs, ctrl->buff_ofs, ctrl->buff_size);

	memcpy_fromio(&r_pos, &info->r_pos, sizeof(r_pos));
	memcpy_fromio(&w_pos, &info->w_pos, sizeof(w_pos));

	n +=  scnprintf(buf + n, size - n, "r_pos:%u, w_pos:%u\n",
			r_pos, w_pos);
	return n;
}
