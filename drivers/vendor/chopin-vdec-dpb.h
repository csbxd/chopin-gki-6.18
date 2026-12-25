/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _CHOPIN_VDEC_DPB_H
#define _CHOPIN_VDEC_DPB_H

#include <linux/types.h>

struct chopin_vdec_dpb {
	void *cpu_addr;
	dma_addr_t dma_addr;
	size_t size;
};

#endif
