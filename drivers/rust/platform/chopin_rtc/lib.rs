// SPDX-License-Identifier: GPL-2.0-only
//! MT6359 RTC. The MT6397 MFD exposes the MT6358 register window and IRQ.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/rtc.rs"]
pub mod calendar;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
use calendar::{ClockIo, Fields, Time};
use hw_traits::{Delay, HwError, HwResult, Regmap};
#[path = "../../kmi/mod.rs"]
mod kmi;

use core::{ffi::c_void, ptr};
use kernel::{bindings as b, prelude::*};
use kmi::{
    irq, platform, regmap,
    rtc::{self, rtc_time, rtc_wkalrm},
    sync,
};

module! {
    type: ChopinRtc,
    name: "chopin_rtc",
    authors: ["Chopin"],
    description: "MT6359 calendar and wake alarm with 1968 epoch",
    license: "GPL",
    alias: ["of:N*T*Cmediatek,mt6358-rtc", "of:N*T*Cmediatek,mt6358-rtcC*", "platform:mt6359-rtc"],
}

struct ChopinRtc;
static MATCHES: platform::Matches<2> = platform::Matches::new([c"mediatek,mt6358-rtc", c""]);
static DRIVER: platform::PlatformDriver = platform::PlatformDriver::new();
// Serialize register transactions, including the read-to-clear IRQ, with the clock domain commit.
static LOCK: sync::Mutex = sync::Mutex::new();

const RTC_IRQF: usize = 0x80;
const RTC_AF: usize = 0x20;
fn check(rc: i32) -> HwResult {
    if rc < 0 {
        Err(HwError::Errno(rc))
    } else {
        Ok(())
    }
}

impl From<Time> for rtc_time {
    fn from(t: Time) -> Self {
        Self {
            tm_sec: t.tm_sec,
            tm_min: t.tm_min,
            tm_hour: t.tm_hour,
            tm_mday: t.tm_mday,
            tm_mon: t.tm_mon,
            tm_year: t.tm_year,
            tm_wday: t.tm_wday,
            tm_yday: t.tm_yday,
            tm_isdst: t.tm_isdst,
        }
    }
}
impl From<&rtc_time> for Time {
    fn from(t: &rtc_time) -> Self {
        Self {
            tm_sec: t.tm_sec,
            tm_min: t.tm_min,
            tm_hour: t.tm_hour,
            tm_mday: t.tm_mday,
            tm_mon: t.tm_mon,
            tm_year: t.tm_year,
            ..Self::default()
        }
    }
}

#[derive(Clone, Copy)]
struct Clock {
    map: *mut b::regmap,
    base: u32,
    rtc: *mut rtc::rtc_device,
}

// The parent owns the 16-bit regmap. Devres releases the IRQ and RTC before this state.
impl Regmap for Clock {
    fn read(&mut self, reg: u32) -> HwResult<u32> {
        let mut val = 0;
        check(unsafe {
            regmap::regmap_read(
                self.map,
                self.base.checked_add(reg).ok_or(HwError::Range)?,
                &mut val,
            )
        })?;
        Ok(val)
    }
    fn write(&mut self, reg: u32, val: u32) -> HwResult {
        check(unsafe {
            regmap::regmap_write(
                self.map,
                self.base.checked_add(reg).ok_or(HwError::Range)?,
                val,
            )
        })
    }
    fn update_bits(&mut self, reg: u32, mask: u32, val: u32) -> HwResult {
        check(unsafe {
            regmap::regmap_update_bits_base(
                self.map,
                self.base.checked_add(reg).ok_or(HwError::Range)?,
                mask,
                val,
                ptr::null_mut(),
                false,
                false,
            )
        })
    }
}
impl Delay for Clock {
    fn delay_us(&mut self, us: u32) {
        unsafe { b::usleep_range_state(us as _, us as usize * 2, b::TASK_UNINTERRUPTIBLE) };
    }
}
impl ClockIo for Clock {
    fn now_ns(&self) -> i64 {
        unsafe { b::ktime_get() }
    }
    fn fields(&mut self, reg: u32) -> HwResult<Fields> {
        let mut data: Fields = [0; 7];
        check(unsafe {
            regmap::regmap_bulk_read(
                self.map,
                self.base.checked_add(reg).ok_or(HwError::Range)?,
                data.as_mut_ptr().cast(),
                data.len(),
            )
        })?;
        Ok(data)
    }
    fn write_fields(&mut self, reg: u32, data: &Fields) -> HwResult {
        check(unsafe {
            regmap::regmap_bulk_write(
                self.map,
                self.base.checked_add(reg).ok_or(HwError::Range)?,
                data.as_ptr().cast(),
                data.len(),
            )
        })
    }
}

// RTC class ops receive the platform device. Its driver data outlives all callbacks.
unsafe fn locked(dev: *mut b::device, f: impl FnOnce(&mut Clock) -> HwResult) -> i32 {
    let mut s = unsafe { *platform::dev_get_drvdata(dev).cast::<Clock>() };
    unsafe { LOCK.with(|| f(&mut s)) }.map_or_else(|e| e.to_errno(), |_| 0)
}

unsafe extern "C" fn read_time(dev: *mut b::device, tm: *mut rtc_time) -> i32 {
    unsafe {
        locked(dev, |s| {
            tm.write(s.time()?.into());
            Ok(())
        })
    }
}
unsafe extern "C" fn set_time(dev: *mut b::device, tm: *mut rtc_time) -> i32 {
    unsafe { locked(dev, |s| s.set_time(&Time::from(&*tm))) }
}
unsafe extern "C" fn read_alarm(dev: *mut b::device, a: *mut rtc_wkalrm) -> i32 {
    unsafe {
        locked(dev, |s| {
            let (enabled, pending, time) = s.read_alarm()?;
            a.write(rtc_wkalrm {
                enabled: enabled as u8,
                pending: pending as u8,
                time: time.into(),
            });
            Ok(())
        })
    }
}
unsafe extern "C" fn set_alarm(dev: *mut b::device, a: *mut rtc_wkalrm) -> i32 {
    unsafe { locked(dev, |s| s.alarm(&Time::from(&(*a).time), (*a).enabled != 0)) }
}
unsafe extern "C" fn alarm_irq_enable(dev: *mut b::device, on: u32) -> i32 {
    unsafe { locked(dev, |s| s.enable(on != 0)) }
}

static OPS: rtc::rtc_class_ops = rtc::rtc_class_ops {
    ioctl: None,
    read_time: Some(read_time),
    set_time: Some(set_time),
    read_alarm: Some(read_alarm),
    set_alarm: Some(set_alarm),
    proc: None,
    alarm_irq_enable: Some(alarm_irq_enable),
    read_offset: None,
    set_offset: None,
    param_get: None,
    param_set: None,
    __kabi_reserved1: 0,
};

unsafe extern "C" fn alarm_irq(_: i32, data: *mut c_void) -> b::irqreturn {
    let mut s = unsafe { *data.cast::<Clock>() };
    match unsafe { LOCK.with(|| s.irq()) } {
        Ok(Some(Ok(()))) => (),
        Ok(Some(Err(e))) => pr_err!("RTC one-shot clear failed ({})\n", e.to_errno()),
        _ => return b::irqreturn::IRQ_NONE,
    }
    unsafe { rtc::rtc_update_irq(s.rtc, 1, RTC_IRQF | RTC_AF) };
    b::irqreturn::IRQ_HANDLED
}

// Use the blocking reboot notifier, before device_shutdown() and before
// interrupts are disabled. PMIC register access and WRTGR polling may sleep.
struct Restart {
    block: b::notifier_block,
    clock: Clock,
}

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn devm_register_reboot_notifier(dev: *mut b::device, nb: *mut b::notifier_block) -> i32;
}

unsafe extern "C" fn reboot(nb: *mut b::notifier_block, event: usize, data: *mut c_void) -> i32 {
    const SYS_RESTART: usize = 1; // linux/reboot.h
    if event == SYS_RESTART && !data.is_null() {
        // SAFETY: the notifier owns a pinned devres allocation. The reboot
        // core supplies a NUL-terminated command for the duration of the call.
        unsafe {
            let mut clock = (*kernel::container_of!(nb, Restart, block)).clock;
            let cmd = kmi::ffi::c_bytes(data.cast());
            if cmd == b"bootloader" {
                match LOCK.with(|| clock.mark_bootloader(cmd)) {
                    Ok(()) => pr_info!("MT6359: bootloader RTC flag committed\n"),
                    Err(e) => pr_err!("MT6359: bootloader RTC flag failed ({})\n", e.to_errno()),
                }
            }
        }
    }
    b::NOTIFY_DONE as i32
}

// pm_wakeirq.h. Let the PM core arm this shared functional IRQ only during suspend.
#[allow(improper_ctypes)]
unsafe extern "C" {
    fn dev_pm_set_wake_irq(dev: *mut b::device, irq: i32) -> i32;
    fn dev_pm_clear_wake_irq(dev: *mut b::device);
}
unsafe extern "C" fn clear_wakeup(data: *mut c_void) {
    unsafe {
        dev_pm_clear_wake_irq(data.cast());
        b::device_wakeup_disable(data.cast());
        b::device_set_wakeup_capable(data.cast(), false);
    }
}

unsafe extern "C" fn probe(pdev: *mut b::platform_device) -> i32 {
    unsafe {
        let dev = &raw mut (*pdev).dev;
        let pmic = (*dev).parent;
        if pmic.is_null() {
            return -(b::ENODEV as i32);
        }
        // mt6397-core gets its regmap from the PMIC wrapper on MT6359.
        let mut map = regmap::dev_get_regmap(pmic, ptr::null());
        if map.is_null() && !(*pmic).parent.is_null() {
            map = regmap::dev_get_regmap((*pmic).parent, ptr::null());
        }
        if map.is_null() {
            return -(b::ENODEV as i32);
        }
        let res = platform::platform_get_resource(pdev, b::IORESOURCE_MEM, 0);
        if res.is_null() {
            return -(b::EINVAL as i32);
        }
        let line = b::platform_get_irq(pdev, 0);
        if line < 0 {
            return line;
        }
        let state = platform::devm_kzalloc(dev, core::mem::size_of::<Clock>(), b::GFP_KERNEL)
            .cast::<Clock>();
        if state.is_null() {
            return -(b::ENOMEM as i32);
        }
        let rtc = rtc::devm_rtc_allocate_device(dev);
        if b::IS_ERR(rtc.cast()) {
            return b::PTR_ERR(rtc.cast()) as i32;
        }
        state.write(Clock {
            map,
            base: (*res).start as u32,
            rtc,
        });
        let restart = platform::devm_kzalloc(dev, core::mem::size_of::<Restart>(), b::GFP_KERNEL)
            .cast::<Restart>();
        if restart.is_null() {
            return -(b::ENOMEM as i32);
        }
        restart.write(Restart {
            block: b::notifier_block {
                notifier_call: Some(reboot),
                ..Default::default()
            },
            clock: *state,
        });
        let rc = devm_register_reboot_notifier(dev, &raw mut (*restart).block);
        if rc < 0 {
            return rc;
        }
        platform::platform_set_drvdata(pdev, state.cast());
        (*rtc).ops = &OPS;
        (*rtc).range_min = calendar::RANGE_MIN;
        (*rtc).range_max = calendar::RANGE_MAX;
        // The RTC class decides whether to expose wakealarm during registration.
        // Request the threaded IRQ last so devres drains it before tearing down the RTC.
        b::device_set_wakeup_capable(dev, true);
        let rc = b::device_wakeup_enable(dev);
        if rc < 0 {
            b::device_set_wakeup_capable(dev, false);
            return rc;
        }
        let rc = dev_pm_set_wake_irq(dev, line);
        if rc < 0 {
            b::device_wakeup_disable(dev);
            b::device_set_wakeup_capable(dev, false);
            return rc;
        }
        let rc = b::devm_add_action_or_reset(dev, Some(clear_wakeup), dev.cast());
        if rc < 0 {
            return rc;
        }
        let rc = rtc::devm_rtc_register_device(THIS_MODULE.as_ptr(), rtc);
        if rc < 0 {
            return rc;
        }
        irq::devm_request_threaded_irq(
            dev,
            line as u32,
            None,
            Some(alarm_irq),
            (b::IRQF_ONESHOT | b::IRQF_TRIGGER_HIGH) as usize,
            c"chopin-rtc".as_ptr(),
            state.cast(),
        )
    }
}

impl kernel::Module for ChopinRtc {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LOCK.init(c"chopin_rtc");
            kernel::error::to_result(DRIVER.register(
                owner.as_ptr(),
                c"chopin_rtc",
                MATCHES.as_ptr(),
                probe,
                None,
            ))?;
        }
        Ok(Self)
    }
}
impl Drop for ChopinRtc {
    fn drop(&mut self) {
        unsafe { DRIVER.unregister() }
    }
}
