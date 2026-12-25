/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CHOPIN_SCP_H
#define _LINUX_CHOPIN_SCP_H

#include <linux/types.h>
#include <linux/notifier.h>

int chopin_scp_audio_register(struct notifier_block *nb);
int chopin_scp_audio_unregister(struct notifier_block *nb);
int chopin_scp_elliptic_fusion_enable(bool enable);
int chopin_scp_audio_region(bool debug, phys_addr_t *base, size_t *size);
int chopin_scp_audio_send(unsigned int id, const void *data, size_t len);
int chopin_scp_audio_receive(unsigned int id, u32 *words, size_t count);

#endif
