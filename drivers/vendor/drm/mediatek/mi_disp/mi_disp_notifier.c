/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Forward MI display notifications to Tier-0 chopin_bus so chopin_drm
 * never duplicates mi_disp_register_client / mi_disp_unregister_client.
 */

#include <linux/chopin_bus.h>
#include <linux/export.h>

int mi_disp_notifier_call_chain(unsigned long val, void *v)
{
	return chopin_bus_disp_notify(val, v);
}
EXPORT_SYMBOL(mi_disp_notifier_call_chain);
