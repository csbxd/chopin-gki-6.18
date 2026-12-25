#ifndef _CHOPIN_MTK_THERMAL_MONITOR_H_
#define _CHOPIN_MTK_THERMAL_MONITOR_H_
#include <linux/thermal.h>
static inline struct thermal_cooling_device *mtk_thermal_cooling_device_register(
	char *type, void *devdata, const struct thermal_cooling_device_ops *ops)
{
	return thermal_cooling_device_register(type, devdata, ops);
}
static inline void mtk_thermal_cooling_device_unregister(struct thermal_cooling_device *cdev)
{
	if (cdev) thermal_cooling_device_unregister(cdev);
}
#endif
