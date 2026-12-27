// SPDX-License-Identifier: GPL-2.0-only
/* 6.18 scripts/Makefile.build runs gendwarfksyms on .c but not .rs.
 * Use the public C prototypes for CRCs; every definition is in lib.rs.
 */
#include <linux/export.h>
#include <linux/chopin_bus.h>

EXPORT_SYMBOL_GPL(chopin_bus_disp_register_notifier);
EXPORT_SYMBOL_GPL(chopin_bus_disp_unregister_notifier);
EXPORT_SYMBOL_GPL(chopin_bus_disp_notify);
EXPORT_SYMBOL_GPL(mi_disp_register_client);
EXPORT_SYMBOL_GPL(mi_disp_unregister_client);
EXPORT_SYMBOL_GPL(chopin_bus_touch_register_ops);
EXPORT_SYMBOL_GPL(chopin_bus_touch_unregister_ops);
EXPORT_SYMBOL_GPL(chopin_bus_touch_gesture_enabled);
EXPORT_SYMBOL_GPL(chopin_bus_touch_doubleclick_enabled);
EXPORT_SYMBOL_GPL(chopin_bus_touch_display_notify);
EXPORT_SYMBOL_GPL(chopin_bus_touch_retention);
EXPORT_SYMBOL_GPL(chopin_bus_thermal_register_ops);
EXPORT_SYMBOL_GPL(chopin_bus_thermal_unregister_ops);
EXPORT_SYMBOL_GPL(chopin_bus_thermal_scene);
EXPORT_SYMBOL_GPL(chopin_bus_thermal_display_notify);
EXPORT_SYMBOL_GPL(chopin_bus_cpu_register_ops);
EXPORT_SYMBOL_GPL(chopin_bus_cpu_unregister_ops);
EXPORT_SYMBOL_GPL(chopin_bus_cpu_set_cluster_max);
EXPORT_SYMBOL_GPL(chopin_bus_cam_register_ops);
EXPORT_SYMBOL_GPL(chopin_bus_cam_unregister_ops);
EXPORT_SYMBOL_GPL(chopin_bus_cam_prepare_codec);
EXPORT_SYMBOL_GPL(chopin_bus_cam_get);
EXPORT_SYMBOL_GPL(chopin_bus_cam_put);
EXPORT_SYMBOL_GPL(chopin_bus_mdp_register_ops);
EXPORT_SYMBOL_GPL(chopin_bus_mdp_unregister_ops);
EXPORT_SYMBOL_GPL(chopin_bus_mdp_get);
EXPORT_SYMBOL_GPL(chopin_bus_mdp_put);
EXPORT_SYMBOL_GPL(chopin_bus_codec_transition_lock);
EXPORT_SYMBOL_GPL(chopin_bus_codec_transition_unlock);
EXPORT_SYMBOL_GPL(chopin_bus_codec_transition_mutex);
