/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CHOPIN_ET7480_H
#define _LINUX_CHOPIN_ET7480_H
#include <linux/notifier.h>
#include <linux/of.h>
enum et_function { ET_MIC_GND_SWAP, ET_USBC_ORIENTATION_CC1, ET_USBC_ORIENTATION_CC2, ET_USBC_DISPLAYPORT_DISCONNECTED, ET_EVENT_MAX };
enum SWITCH_STATUS { SWITCH_STATUS_INVALID = 0, SWITCH_STATUS_NOT_CONNECTED, SWITCH_STATUS_USB_MODE, SWITCH_STATUS_HEADSET_MODE, SWITCH_STATUS_MAX };
int chopin_et7480_direction(void);
int chopin_et7480_register(struct notifier_block *nb);
int chopin_et7480_unregister(struct notifier_block *nb);
int et7480_reg_notifier(struct notifier_block *nb, struct device_node *node);
int et7480_unreg_notifier(struct notifier_block *nb, struct device_node *node);
int et7480_switch_event(struct device_node *node, enum et_function event);
enum SWITCH_STATUS et7480_get_switch_mode(void);
int et7480_switch_mode(enum SWITCH_STATUS val);
#endif
