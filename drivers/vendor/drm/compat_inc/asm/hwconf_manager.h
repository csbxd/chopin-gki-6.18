#ifndef _CHOPIN_HWCONF_MANAGER_H_
#define _CHOPIN_HWCONF_MANAGER_H_
static inline int register_hw_component_info(char *component_name) { return 0; }
static inline int add_hw_component_info(char *component_name, char *key, char *value) { return 0; }
static inline int unregister_hw_component_info(char *component_name) { return 0; }
static inline int update_hw_monitor_info(char *component_name, char *mon_key, char *mon_value) { return 0; }
static inline int register_hw_monitor_info(char *component_name) { return 0; }
static inline int add_hw_monitor_info(char *component_name, char *mon_key, char *mon_value) { return 0; }
#endif
