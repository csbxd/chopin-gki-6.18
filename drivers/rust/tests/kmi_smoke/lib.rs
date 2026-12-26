// SPDX-License-Identifier: GPL-2.0-only
//! Link and kCFI fixture. Never probe hardware or publish fake devices.
mod callbacks;
#[path = "../../kmi/mod.rs"]
mod kmi;

use kernel::{bindings as b, prelude::*};
use kmi::{
    clk, firmware, gpio, i2c, input, irq, misc, of, platform, power_supply, regmap, regulator, rtc, spi,
    thermal, wdt, work,
};

module! {
    type: Smoke,
    name: "kmi_smoke",
    authors: ["Chopin"],
    description: "Chopin Android 17 Rust driver link checks",
    license: "GPL",
}

struct Smoke;

// Taking each function's address behind an optimization barrier keeps real
// relocations in the KO, including the imports of inline Rust wrappers.
macro_rules! link {
    ($module:ident: $($symbol:ident),+ $(,)?) => {
        $(core::hint::black_box($module::$symbol as *const ());)+
    };
}

static MATCHES: platform::Matches<2> = platform::Matches::new([c"chopin,kmi-smoke", c""]);
static DRIVER: platform::PlatformDriver = platform::PlatformDriver::new();
static MISC: misc::Misc = misc::Misc::new();

impl kernel::Module for Smoke {
    fn init(_: &'static ThisModule) -> Result<Self> {
        core::hint::black_box((MATCHES.as_ptr(), &DRIVER, &MISC));
        link!(platform: __platform_driver_register, platform_driver_unregister,
            devm_platform_ioremap_resource, devm_ioremap_resource, platform_get_resource,
            platform_get_drvdata, platform_set_drvdata, devm_kzalloc);
        link!(i2c: i2c_register_driver, i2c_del_driver, i2c_add_numbered_adapter, i2c_del_adapter,
            i2c_transfer, i2c_smbus_read_byte_data, i2c_smbus_write_byte_data,
            i2c_smbus_read_word_data, i2c_smbus_write_word_data, i2c_smbus_read_i2c_block_data,
            i2c_smbus_write_i2c_block_data, i2c_set_clientdata, i2c_get_clientdata);
        link!(spi: __spi_register_driver, spi_unregister_driver, driver_unregister,
            spi_setup, spi_sync, spi_write_then_read, spi_message_init, spi_message_add_tail,
            spi_get_drvdata, spi_set_drvdata);
        link!(power_supply: devm_power_supply_register, power_supply_get_drvdata, power_supply_changed,
            power_supply_get_by_name, power_supply_put, power_supply_get_property, power_supply_set_property);
        link!(input: devm_input_allocate_device, input_register_device, input_set_capability, input_event,
            input_sync, input_report_key, input_report_abs, input_set_abs_params, input_mt_init_slots,
            input_mt_slot, input_mt_report_slot_state, input_mt_sync_frame);
        link!(clk: devm_clk_get, devm_clk_get_optional, clk_prepare_enable, clk_disable_unprepare,
            clk_get_rate, clk_set_rate, devm_clk_hw_register, clk_hw_register_gate, devm_of_clk_add_hw_provider,
            of_clk_hw_onecell_get, clk_hw_unregister_gate);
        link!(regulator: devm_regulator_get, regulator_enable, regulator_disable, regulator_set_voltage,
            regulator_get_voltage, devm_regulator_register, rdev_get_drvdata, rdev_get_id);
        link!(rtc: devm_rtc_allocate_device, devm_rtc_register_device, rtc_update_irq);
        link!(firmware: request_firmware, release_firmware);
        use firmware::FirmwareGuard;
        use kmi::io::MmioRegion;
        link!(FirmwareGuard: request, as_slice);
        link!(MmioRegion: read32, write32, update32, poll_until);
        link!(wdt: devm_watchdog_register_device, watchdog_set_drvdata, watchdog_get_drvdata,
            watchdog_init_timeout, watchdog_set_restart_priority, sysfs_emit, kernel_restart);
        link!(gpio: devm_gpiod_get, devm_gpiod_get_optional, gpiod_set_value, gpiod_set_value_cansleep,
            gpiod_get_value, gpiod_get_value_cansleep, gpiod_direction_input, gpiod_direction_output, gpiod_to_irq);
        link!(regmap: dev_get_regmap, regmap_read, regmap_write, regmap_update_bits_base,
            regmap_bulk_read, regmap_bulk_write);
        link!(irq: devm_request_threaded_irq, devm_request_irq, enable_irq, disable_irq,
            disable_irq_nosync, enable_irq_wake, disable_irq_wake);
        link!(thermal: thermal_zone_get_zone_by_name, thermal_zone_get_temp,
            thermal_of_cooling_device_register, thermal_cooling_device_unregister);
        link!(work: init_delayed_work, schedule_delayed_work, cancel_delayed_work_sync,
            queue_freezable_delayed_work, mod_freezable_delayed_work, queue_freezable_work,
            queue_unfreezable_work);
        link!(of: of_property_read_u32, of_property_read_bool, of_property_read_string, of_parse_phandle);
        link!(b: compat_ptr_ioctl);
        use kmi::proc;
        link!(proc: proc_mkdir, proc_create_data, proc_remove);
        link!(b: single_open, seq_read, seq_lseek, single_release, seq_printf,
            em_dev_register_perf_domain, em_pd_get, get_cpu_device, freq_qos_add_request,
            freq_qos_update_request, freq_qos_remove_request, cpufreq_cpu_get, cpufreq_cpu_put,
            get_cpu_idle_time, available_idle_cpu, refresh_frequency_limits);
        use misc::Misc;
        use platform::PlatformDriver;
        link!(Misc: init, init_ops, register, unregister);
        link!(PlatformDriver: register, unregister);
        Ok(Self)
    }
}
