/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CHOPIN_BUS_H
#define _LINUX_CHOPIN_BUS_H

#include <linux/types.h>

struct module;
struct mutex;
struct notifier_block;
struct chopin_mdp_gce_ops;

/* Sleepable calls. Keep tables immutable and live until unregister returns.
 * Unregister drains callbacks; do not re-enter the same service from a callback.
 */
struct chopin_bus_touch_ops {
	bool (*gesture_enabled)(void);
	bool (*doubleclick_enabled)(void);
	void (*display_notify)(bool on, u64 generation, bool replay);
	void (*retention)(bool retained);
};
struct chopin_bus_thermal_ops {
	int (*scene)(void);
	void (*display_notify)(bool on);
};
struct chopin_bus_cpu_ops {
	int (*set_cluster_max)(int cluster, int max_khz);
};
struct chopin_bus_cam_ops {
	struct module *(*owner)(void);
	int (*ccu_power)(bool on);
	int (*ccu_lookup)(int fd, void **buf, size_t *size, u32 *low);
	void (*ccu_put)(void *buf);
	int (*prepare_codec)(void);
};
struct chopin_bus_mdp_ops {
	struct module *owner;
	const struct chopin_mdp_gce_ops *gce;
};

/* Synchronous MI display events; data is borrowed for the duration of notify. */
int chopin_bus_disp_register_notifier(struct notifier_block *nb);
int chopin_bus_disp_unregister_notifier(struct notifier_block *nb);
int chopin_bus_disp_notify(unsigned long event, void *data);
int mi_disp_register_client(struct notifier_block *nb);
int mi_disp_unregister_client(struct notifier_block *nb);

int chopin_bus_touch_register_ops(const struct chopin_bus_touch_ops *ops);
int chopin_bus_touch_unregister_ops(const struct chopin_bus_touch_ops *ops);
bool chopin_bus_touch_gesture_enabled(void);
bool chopin_bus_touch_doubleclick_enabled(void);
void chopin_bus_touch_display_notify(bool on);
void chopin_bus_touch_retention(bool retained);

int chopin_bus_thermal_register_ops(const struct chopin_bus_thermal_ops *ops);
int chopin_bus_thermal_unregister_ops(const struct chopin_bus_thermal_ops *ops);
int chopin_bus_thermal_scene(void);
void chopin_bus_thermal_display_notify(bool on);
int chopin_bus_cpu_register_ops(const struct chopin_bus_cpu_ops *ops);
int chopin_bus_cpu_unregister_ops(const struct chopin_bus_cpu_ops *ops);
int chopin_bus_cpu_set_cluster_max(int cluster, int max_khz);
int chopin_bus_cam_register_ops(const struct chopin_bus_cam_ops *ops);
int chopin_bus_cam_unregister_ops(const struct chopin_bus_cam_ops *ops);
/* Pin the ISP while holding its routes or imported region-7 mappings. */
const struct chopin_bus_cam_ops *chopin_bus_cam_get(void);
void chopin_bus_cam_put(const struct chopin_bus_cam_ops *ops);
int chopin_bus_cam_prepare_codec(void);

/* MDP provider tables are module-static. Pair each successful get with put. */
int chopin_bus_mdp_register_ops(const struct chopin_bus_mdp_ops *ops);
int chopin_bus_mdp_unregister_ops(const struct chopin_bus_mdp_ops *ops);
const struct chopin_bus_mdp_ops *chopin_bus_mdp_get(void);
void chopin_bus_mdp_put(const struct chopin_bus_mdp_ops *ops);

void chopin_bus_codec_transition_lock(void);
void chopin_bus_codec_transition_unlock(void);
struct mutex *chopin_bus_codec_transition_mutex(void);
#endif
