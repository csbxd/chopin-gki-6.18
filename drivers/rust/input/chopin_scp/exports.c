// SPDX-License-Identifier: GPL-2.0-only
/* Public C declarations let gendwarfksyms derive stable module CRCs. */
#include <linux/export.h>
#include <linux/chopin_scp.h>
#include <linux/notifier.h>

static ATOMIC_NOTIFIER_HEAD(chopin_elliptic_chain);

int chopin_scp_notifier_register(struct notifier_block *nb);
int chopin_scp_notifier_unregister(struct notifier_block *nb);
int chopin_scp_notifier_call(unsigned long event, void *data);

int chopin_scp_notifier_register(struct notifier_block *nb)
{
	return atomic_notifier_chain_register(&chopin_elliptic_chain, nb);
}

int chopin_scp_notifier_unregister(struct notifier_block *nb)
{
	return atomic_notifier_chain_unregister(&chopin_elliptic_chain, nb);
}

int chopin_scp_notifier_call(unsigned long event, void *data)
{
	return atomic_notifier_call_chain(&chopin_elliptic_chain, event, data);
}


EXPORT_SYMBOL_GPL(chopin_scp_audio_register);
EXPORT_SYMBOL_GPL(chopin_scp_audio_unregister);
EXPORT_SYMBOL_GPL(chopin_scp_elliptic_fusion_enable);
EXPORT_SYMBOL_GPL(chopin_scp_audio_region);
EXPORT_SYMBOL_GPL(chopin_scp_audio_send);
EXPORT_SYMBOL_GPL(chopin_scp_audio_receive);
