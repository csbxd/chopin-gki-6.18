// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clang reference tags for the Rust probes in callbacks.rs. No function
 * here is called. Verify type compatibility with every kernel table field
 * (including aliases of the same signature) in this exact DDK build.
 */
#include <linux/clk-provider.h>
#include <linux/fs.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/leds.h>
#include <linux/dma-buf.h>
#include <linux/iommu.h>
#include <linux/mm.h>
#include <linux/of_reserved_mem.h>
#include <linux/scatterlist.h>
#include <linux/wait.h>
#include <linux/usb/typec.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/power_supply.h>
#include <linux/regulator/driver.h>
#include <linux/rtc.h>
#include <linux/spi/spi.h>
#include <linux/thermal.h>
#include <linux/watchdog.h>

#define CHECK(table, field, first) \
	static_assert(__same_type(((struct table *)0)->field, &c_kmi_##table##_##first))

/* An address-taken function is required for Clang to emit the kCFI word. */
#define REFERENCE(fn, ret, body, ...) \
	static noinline ret fn(__VA_ARGS__) { body; } \
	static typeof(&fn) const __used ref_##fn = &fn

#define PROBE(table, field, ret, body, ...) \
	REFERENCE(c_kmi_##table##_##field, ret, body, __VA_ARGS__); \
	CHECK(table, field, field)

PROBE(clk_ops, prepare, int, return 0,
      struct clk_hw *a0);
CHECK(clk_ops, is_prepared, prepare);
CHECK(clk_ops, enable, prepare);
CHECK(clk_ops, is_enabled, prepare);
CHECK(clk_ops, save_context, prepare);
CHECK(clk_ops, get_phase, prepare);
CHECK(clk_ops, init, prepare);

PROBE(clk_ops, unprepare, void, return,
      struct clk_hw *a0);
CHECK(clk_ops, unprepare_unused, unprepare);
CHECK(clk_ops, disable, unprepare);
CHECK(clk_ops, disable_unused, unprepare);
CHECK(clk_ops, restore_context, unprepare);
CHECK(clk_ops, terminate, unprepare);

PROBE(clk_ops, recalc_rate, unsigned long, return 0,
      struct clk_hw *a0, unsigned long a1);
CHECK(clk_ops, recalc_accuracy, recalc_rate);

PROBE(clk_ops, round_rate, long, return 0,
      struct clk_hw *a0, unsigned long a1, unsigned long *a2);

PROBE(clk_ops, determine_rate, int, return 0,
      struct clk_hw *a0, struct clk_rate_request *a1);

PROBE(clk_ops, set_parent, int, return 0,
      struct clk_hw *a0, u8 a1);

PROBE(clk_ops, get_parent, u8, return 0,
      struct clk_hw *a0);

PROBE(clk_ops, set_rate, int, return 0,
      struct clk_hw *a0, unsigned long a1, unsigned long a2);
CHECK(clk_ops, pre_rate_change, set_rate);
CHECK(clk_ops, post_rate_change, set_rate);

PROBE(clk_ops, set_rate_and_parent, int, return 0,
      struct clk_hw *a0, unsigned long a1, unsigned long a2, u8 a3);

PROBE(clk_ops, set_phase, int, return 0,
      struct clk_hw *a0, int a1);

PROBE(clk_ops, get_duty_cycle, int, return 0,
      struct clk_hw *a0, struct clk_duty *a1);
CHECK(clk_ops, set_duty_cycle, get_duty_cycle);

PROBE(clk_ops, debug_init, void, return,
      struct clk_hw *a0, struct dentry *a1);

PROBE(file_operations, read, ssize_t, return 0,
      struct file *a0, char *a1, size_t a2, loff_t *a3);

PROBE(file_operations, write, ssize_t, return 0,
      struct file *a0, const char *a1, size_t a2, loff_t *a3);

PROBE(file_operations, poll, __poll_t, return 0,
      struct file *a0, struct poll_table_struct *a1);

PROBE(file_operations, unlocked_ioctl, long, return 0,
      struct file *a0, unsigned int a1, unsigned long a2);
CHECK(file_operations, compat_ioctl, unlocked_ioctl);

PROBE(file_operations, open, int, return 0,
      struct inode *a0, struct file *a1);
CHECK(file_operations, release, open);

PROBE(i2c_algorithm, xfer, int, return 0,
      struct i2c_adapter *a0, struct i2c_msg *a1, int a2);
CHECK(i2c_algorithm, xfer_atomic, xfer);

PROBE(i2c_algorithm, smbus_xfer, int, return 0,
      struct i2c_adapter *a0, u16 a1, unsigned short a2, char a3, u8 a4, int a5, union i2c_smbus_data *a6);
CHECK(i2c_algorithm, smbus_xfer_atomic, smbus_xfer);

PROBE(i2c_algorithm, functionality, u32, return 0,
      struct i2c_adapter *a0);

PROBE(i2c_driver, probe, int, return 0,
      struct i2c_client *a0);

PROBE(i2c_driver, remove, void, return,
      struct i2c_client *a0);
CHECK(i2c_driver, shutdown, remove);

PROBE(i2c_driver, alert, void, return,
      struct i2c_client *a0, enum i2c_alert_protocol a1, unsigned int a2);

PROBE(i2c_driver, command, int, return 0,
      struct i2c_client *a0, unsigned int a1, void *a2);

PROBE(i2c_driver, detect, int, return 0,
      struct i2c_client *a0, struct i2c_board_info *a1);

PROBE(input_dev, setkeycode, int, return 0,
      struct input_dev *a0, const struct input_keymap_entry *a1, unsigned int *a2);

PROBE(input_dev, getkeycode, int, return 0,
      struct input_dev *a0, struct input_keymap_entry *a1);

PROBE(input_dev, open, int, return 0,
      struct input_dev *a0);

PROBE(input_dev, close, void, return,
      struct input_dev *a0);

PROBE(input_dev, flush, int, return 0,
      struct input_dev *a0, struct file *a1);

PROBE(input_dev, event, int, return 0,
      struct input_dev *a0, unsigned int a1, unsigned int a2, int a3);

PROBE(irqaction, handler, irqreturn_t, return 0,
      int a0, void *a1);
CHECK(irqaction, thread_fn, handler);

PROBE(platform_driver, probe, int, return 0,
      struct platform_device *a0);

PROBE(platform_driver, remove, void, return,
      struct platform_device *a0);

PROBE(power_supply_desc, get_property, int, return 0,
      struct power_supply *a0, enum power_supply_property a1, union power_supply_propval *a2);

PROBE(power_supply_desc, set_property, int, return 0,
      struct power_supply *a0, enum power_supply_property a1, const union power_supply_propval *a2);

PROBE(power_supply_desc, property_is_writeable, int, return 0,
      struct power_supply *a0, enum power_supply_property a1);

PROBE(power_supply_desc, external_power_changed, void, return,
      struct power_supply *a0);

PROBE(regulator_desc, of_parse_cb, int, return 0,
      struct device_node *a0, const struct regulator_desc *a1, struct regulator_config *a2);

PROBE(regulator_desc, init_cb, int, return 0,
      struct regulator_dev *a0, struct regulator_config *a1);

PROBE(regulator_desc, of_map_mode, unsigned int, return 0,
      unsigned int a0);

PROBE(regulator_ops, list_voltage, int, return 0,
      struct regulator_dev *a0, unsigned int a1);
CHECK(regulator_ops, set_voltage_sel, list_voltage);
CHECK(regulator_ops, set_mode, list_voltage);
CHECK(regulator_ops, set_suspend_mode, list_voltage);

PROBE(regulator_ops, set_voltage, int, return 0,
      struct regulator_dev *a0, int a1, int a2, unsigned int *a3);

PROBE(regulator_ops, map_voltage, int, return 0,
      struct regulator_dev *a0, int a1, int a2);
CHECK(regulator_ops, set_current_limit, map_voltage);
CHECK(regulator_ops, set_voltage_time, map_voltage);

PROBE(regulator_ops, get_voltage, int, return 0,
      struct regulator_dev *a0);
CHECK(regulator_ops, get_voltage_sel, get_voltage);
CHECK(regulator_ops, get_current_limit, get_voltage);
CHECK(regulator_ops, enable, get_voltage);
CHECK(regulator_ops, disable, get_voltage);
CHECK(regulator_ops, is_enabled, get_voltage);
CHECK(regulator_ops, enable_time, get_voltage);
CHECK(regulator_ops, set_soft_start, get_voltage);
CHECK(regulator_ops, get_status, get_voltage);
CHECK(regulator_ops, set_suspend_enable, get_voltage);
CHECK(regulator_ops, set_suspend_disable, get_voltage);
CHECK(regulator_ops, resume, get_voltage);
CHECK(regulator_ops, set_pull_down, get_voltage);

PROBE(regulator_ops, set_input_current_limit, int, return 0,
      struct regulator_dev *a0, int a1);
CHECK(regulator_ops, set_ramp_delay, set_input_current_limit);
CHECK(regulator_ops, set_load, set_input_current_limit);
CHECK(regulator_ops, set_suspend_voltage, set_input_current_limit);

PROBE(regulator_ops, set_over_current_protection, int, return 0,
      struct regulator_dev *a0, int a1, int a2, bool a3);
CHECK(regulator_ops, set_over_voltage_protection, set_over_current_protection);
CHECK(regulator_ops, set_under_voltage_protection, set_over_current_protection);
CHECK(regulator_ops, set_thermal_protection, set_over_current_protection);

PROBE(regulator_ops, set_active_discharge, int, return 0,
      struct regulator_dev *a0, bool a1);
CHECK(regulator_ops, set_bypass, set_active_discharge);

PROBE(regulator_ops, get_mode, unsigned int, return 0,
      struct regulator_dev *a0);

PROBE(regulator_ops, get_error_flags, int, return 0,
      struct regulator_dev *a0, unsigned int *a1);

PROBE(regulator_ops, set_voltage_time_sel, int, return 0,
      struct regulator_dev *a0, unsigned int a1, unsigned int a2);

PROBE(regulator_ops, get_optimum_mode, unsigned int, return 0,
      struct regulator_dev *a0, int a1, int a2, int a3);

PROBE(regulator_ops, get_bypass, int, return 0,
      struct regulator_dev *a0, bool *a1);

PROBE(rtc_class_ops, ioctl, int, return 0,
      struct device *a0, unsigned int a1, unsigned long a2);

PROBE(rtc_class_ops, read_time, int, return 0,
      struct device *a0, struct rtc_time *a1);
CHECK(rtc_class_ops, set_time, read_time);

PROBE(rtc_class_ops, read_alarm, int, return 0,
      struct device *a0, struct rtc_wkalrm *a1);
CHECK(rtc_class_ops, set_alarm, read_alarm);

PROBE(rtc_class_ops, proc, int, return 0,
      struct device *a0, struct seq_file *a1);

PROBE(rtc_class_ops, alarm_irq_enable, int, return 0,
      struct device *a0, unsigned int a1);

PROBE(rtc_class_ops, read_offset, int, return 0,
      struct device *a0, long *a1);

PROBE(rtc_class_ops, set_offset, int, return 0,
      struct device *a0, long a1);

PROBE(rtc_class_ops, param_get, int, return 0,
      struct device *a0, struct rtc_param *a1);
CHECK(rtc_class_ops, param_set, param_get);

PROBE(rtc_timer, func, void, return,
      struct rtc_device *a0);

PROBE(spi_driver, probe, int, return 0,
      struct spi_device *a0);

PROBE(spi_driver, remove, void, return,
      struct spi_device *a0);
CHECK(spi_driver, shutdown, remove);

PROBE(spi_message, complete, void, return,
      void *a0);

PROBE(thermal_cooling_device_ops, get_max_state, int, return 0,
      struct thermal_cooling_device *a0, unsigned long *a1);
CHECK(thermal_cooling_device_ops, get_cur_state, get_max_state);

PROBE(thermal_cooling_device_ops, set_cur_state, int, return 0,
      struct thermal_cooling_device *a0, unsigned long a1);

PROBE(thermal_cooling_device_ops, get_requested_power, int, return 0,
      struct thermal_cooling_device *a0, u32 *a1);

PROBE(thermal_cooling_device_ops, state2power, int, return 0,
      struct thermal_cooling_device *a0, unsigned long a1, u32 *a2);

PROBE(thermal_cooling_device_ops, power2state, int, return 0,
      struct thermal_cooling_device *a0, u32 a1, unsigned long *a2);

PROBE(timer_list, function, void, return,
      struct timer_list *a0);

PROBE(watchdog_ops, start, int, return 0,
      struct watchdog_device *a0);
CHECK(watchdog_ops, stop, start);
CHECK(watchdog_ops, ping, start);

PROBE(watchdog_ops, status, unsigned int, return 0,
      struct watchdog_device *a0);
CHECK(watchdog_ops, get_timeleft, status);

PROBE(watchdog_ops, set_timeout, int, return 0,
      struct watchdog_device *a0, unsigned int a1);
CHECK(watchdog_ops, set_pretimeout, set_timeout);

PROBE(watchdog_ops, restart, int, return 0,
      struct watchdog_device *a0, unsigned long a1, void *a2);

PROBE(watchdog_ops, ioctl, long, return 0,
      struct watchdog_device *a0, unsigned int a1, unsigned long a2);

PROBE(work_struct, func, void, return,
      struct work_struct *a0);

REFERENCE(c_kmi_clk_provider_get, struct clk_hw *, return 0,
      struct of_phandle_args *a0, void *a1);
static_assert(__same_type(&of_clk_hw_onecell_get, &c_kmi_clk_provider_get));

#include <linux/proc_fs.h>
#include <linux/energy_model.h>
#include <linux/cpufreq.h>
static_assert(sizeof(struct proc_ops) == 96);
static_assert(offsetof(struct proc_ops, proc_open) == 8);
static_assert(offsetof(struct proc_ops, proc_read) == 16);
static_assert(offsetof(struct proc_ops, proc_read_iter) == 24);
static_assert(offsetof(struct proc_ops, proc_write) == 32);
static_assert(offsetof(struct proc_ops, proc_lseek) == 40);
static_assert(offsetof(struct proc_ops, proc_release) == 48);
static_assert(offsetof(struct proc_ops, proc_poll) == 56);
static_assert(offsetof(struct proc_ops, proc_ioctl) == 64);
static_assert(offsetof(struct proc_ops, proc_compat_ioctl) == 72);
static_assert(offsetof(struct proc_ops, proc_mmap) == 80);
static_assert(offsetof(struct proc_ops, proc_get_unmapped_area) == 88);
PROBE(proc_ops, proc_open, int, return 0, struct inode *i, struct file *f);
CHECK(proc_ops, proc_release, proc_open);
PROBE(proc_ops, proc_read, ssize_t, return 0, struct file *f, char *p, size_t n, loff_t *o);
PROBE(proc_ops, proc_write, ssize_t, return 0, struct file *f, const char *p, size_t n, loff_t *o);
PROBE(proc_ops, proc_lseek, loff_t, return 0, struct file *f, loff_t o, int w);
PROBE(em_data_callback, active_power, int, return 0, struct device *d, unsigned long *p, unsigned long *f);
PROBE(cpufreq_driver, register_em, void, return, struct cpufreq_policy *p);

static_assert(sizeof(struct wait_queue_entry) == 40);
static_assert(offsetof(struct reserved_mem, base) == 24);
static_assert(sizeof(struct vm_area_struct) == 256);
static_assert(__alignof__(struct vm_area_struct) == 64);
static_assert(offsetof(struct device, dma_parms) == 688);
static_assert(sizeof(struct device_dma_parameters) == 16);
static_assert(offsetof(struct dma_buf, file) == 8);
static_assert(offsetof(struct sg_table, nents) == 8);
static_assert(offsetof(struct scatterlist, dma_length) == 24);
static_assert(offsetof(struct iommu_domain, geometry) == 40);
static_assert(sizeof(struct typec_capability) == 88);
static_assert(offsetof(struct typec_capability, ops) == 64);
static_assert(sizeof(struct typec_operations) == 88);
static_assert(offsetof(struct typec_operations, dr_set) == 8);
PROBE(typec_operations, try_role, int, return 0, struct typec_port *port, int role);
PROBE(typec_operations, dr_set, int, return 0, struct typec_port *port, enum typec_data_role role);
PROBE(typec_operations, pr_set, int, return 0, struct typec_port *port, enum typec_role role);
CHECK(typec_operations, vconn_set, pr_set);
PROBE(typec_operations, port_type_set, int, return 0, struct typec_port *port, enum typec_port_type type);
PROBE(typec_operations, pd_get, struct usb_power_delivery **, return NULL, struct typec_port *port);
PROBE(typec_operations, pd_set, int, return 0, struct typec_port *port, struct usb_power_delivery *pd);
PROBE(typec_operations, default_usb_mode_set, int, return 0, struct typec_port *port, enum usb_mode mode);
CHECK(typec_operations, enter_usb_mode, default_usb_mode_set);
static_assert(offsetof(struct typec_partner_desc, pd_revision) == 16);
static_assert(sizeof(struct clk_hw_onecell_data) == 8);
static_assert(sizeof_field(struct clk_hw_onecell_data, num) == 4);
static_assert(offsetof(struct clk_hw_onecell_data, hws) == 8);

static_assert(sizeof(struct led_classdev) == 448);
static_assert(offsetof(struct led_classdev, brightness_set) == 32);
static_assert(offsetof(struct led_classdev, brightness_set_blocking) == 40);
PROBE(led_classdev, brightness_set, void, return,
      struct led_classdev *led, enum led_brightness level);
PROBE(led_classdev, brightness_set_blocking, int, return 0,
      struct led_classdev *led, enum led_brightness level);

static_assert(sizeof(struct ff_device) == 136);
static_assert(offsetof(struct ff_effect, u) == 16);
PROBE(ff_device, upload, int, return 0,
      struct input_dev *dev, struct ff_effect *effect, struct ff_effect *old);
PROBE(ff_device, erase, int, return 0, struct input_dev *dev, int id);
PROBE(ff_device, playback, int, return 0, struct input_dev *dev, int id, int value);
PROBE(ff_device, set_gain, void, return, struct input_dev *dev, u16 gain);
CHECK(ff_device, set_autocenter, set_gain);
PROBE(ff_device, destroy, void, return, struct ff_device *ff);

PROBE(typec_partner_desc, attach, void, return,
      struct typec_partner *partner, struct device *dev);
CHECK(typec_partner_desc, deattach, attach);
