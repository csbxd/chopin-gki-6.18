// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 Consumer IR transmitter using PWM1 memory mode.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../hw/src/irtx.rs"]
pub mod irtx;
#[path = "../../kmi/mod.rs"]
mod kmi;

use core::{
    ffi::{c_char, c_void},
    ptr,
};
use kernel::{bindings as b, error, prelude::*};
use kmi::{
    clk,
    misc::{self, Operations},
    platform,
    sync::{Mutex, Storage},
};

module! {
    type: ChopinIrtx,
    name: "chopin_irtx",
    authors: ["Chopin"],
    description: "MT6893 PWM infrared transmitter",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-irtx-pwm"],
}

const EFAULT: isize = -(b::EFAULT as isize);
const EINVAL: isize = -(b::EINVAL as isize);
const ENOMEM: isize = -(b::ENOMEM as isize);
const ENOTTY: isize = -(b::ENOTTY as isize);
use hw_traits::{HwError, HwResult, Mmio};
use irtx::*;
#[allow(improper_ctypes)]
unsafe extern "C" {
    fn msleep_interruptible(ms: u32) -> usize;
    fn devm_pinctrl_get(dev: *mut b::device) -> *mut c_void;
    fn pinctrl_lookup_state(p: *mut c_void, name: *const c_char) -> *mut c_void;
    fn pinctrl_select_state(p: *mut c_void, state: *mut c_void) -> i32;
}

struct ChopinIrtx;
struct State {
    dev: *mut b::device,
    regs: *mut u8,
    hclk: *mut b::clk,
    pwmclk: *mut b::clk,
    mainclk: *mut b::clk,
    pinctrl: *mut c_void,
    idle: *mut c_void,
    active: *mut c_void,
    config: Config,
    owner: *mut b::file,
}

static DRIVER: platform::PlatformDriver = platform::PlatformDriver::new();
static MATCHES: platform::Matches<2> = platform::Matches::new([c"xiaomi,chopin-irtx-pwm", c""]);
static STATE: Storage<*mut State> = Storage::zeroed();

static MISC: misc::Misc = misc::Misc::new();
static LOCK: Mutex = Mutex::new();
static LOCK_NAME: &core::ffi::CStr = c"chopin_irtx";

struct Registers(*mut u8);
impl Mmio for Registers {
    fn read32(&mut self, r: usize) -> HwResult<u32> {
        Ok(unsafe { b::readl(self.0.add(r).cast()) })
    }
    fn write32(&mut self, r: usize, v: u32) -> HwResult {
        unsafe { b::writel(v, self.0.add(r).cast()) };
        Ok(())
    }
}
unsafe fn set_pin(s: &State, active: bool) -> i32 {
    unsafe { pinctrl_select_state(s.pinctrl, if active { s.active } else { s.idle }) }
}

unsafe fn clocks(s: &State, enable: bool) -> i32 {
    if !enable {
        unsafe {
            clk::clk_disable_unprepare(s.pwmclk);
            clk::clk_disable_unprepare(s.mainclk);
            clk::clk_disable_unprepare(s.hclk);
        }
        return 0;
    }
    let result = unsafe { clk::clk_prepare_enable(s.hclk) };
    if result != 0 {
        return result;
    }
    let result = unsafe { clk::clk_prepare_enable(s.mainclk) };
    if result != 0 {
        unsafe {
            clk::clk_disable_unprepare(s.hclk);
        }
        return result;
    }
    let result = unsafe { clk::clk_prepare_enable(s.pwmclk) };
    if result != 0 {
        unsafe {
            clk::clk_disable_unprepare(s.mainclk);
            clk::clk_disable_unprepare(s.hclk);
        }
    }
    result
}

unsafe extern "C" fn open(_inode: *mut b::inode, file: *mut b::file) -> i32 {
    unsafe {
        LOCK.with(|| {
            let Some(s) = STATE.ptr().read().as_mut() else {
                return -(b::ENODEV as i32);
            };
            if !s.owner.is_null() {
                return -(b::EBUSY as i32);
            }
            s.owner = file;
            0
        })
    }
}
unsafe extern "C" fn release(_: *mut b::inode, file: *mut b::file) -> i32 {
    unsafe {
        LOCK.with(|| {
            if let Some(s) = STATE.ptr().read().as_mut().filter(|s| s.owner == file) {
                s.owner = ptr::null_mut();
            }
        })
    };
    0
}
// Check the open file under the removal lock, including across unbind/rebind.
fn access(file: *mut b::file, f: impl FnOnce(&mut State) -> isize) -> isize {
    unsafe {
        LOCK.with(|| {
            STATE
                .ptr()
                .read()
                .as_mut()
                .filter(|s| s.owner == file)
                .map_or(-(b::ENODEV as isize), f)
        })
    }
}
unsafe extern "C" fn read_user(
    _file: *mut b::file,
    _out: *mut c_char,
    _count: usize,
    _off: *mut b::loff_t,
) -> isize {
    0
}

unsafe extern "C" fn write_user(
    file: *mut b::file,
    input: *const c_char,
    count: usize,
    _off: *mut b::loff_t,
) -> isize {
    if count == 0 {
        return 0;
    }
    let Ok(words) = words(count) else {
        return EINVAL;
    };
    access(file, |s| unsafe {
        let mut dma = 0;
        let buffer = b::dma_alloc_attrs(s.dev, count, &mut dma, b::GFP_KERNEL, 0);
        if buffer.is_null() {
            return ENOMEM;
        }
        let rc = if b::copy_from_user(buffer, input.cast(), count) != 0 {
            EFAULT
        } else {
            let duration = buffer.cast::<u32>().add(words).read();
            match s.config.frame(count, duration) {
                Ok(frame) => transmit(s, frame, dma)
                    .map_or_else(|e| e.to_errno() as isize, |()| count as isize),
                Err(_) => EINVAL,
            }
        };
        b::dma_free_attrs(s.dev, count, buffer, dma, 0);
        rc
    })
}
unsafe fn transmit(s: &State, frame: Frame, dma: u64) -> HwResult {
    unsafe {
        let rc = clocks(s, true);
        if rc != 0 {
            return Err(HwError::Errno(rc));
        }
        let mut regs = Registers(s.regs);
        let result = frame.prepare(&mut regs, dma).and_then(|()| {
            let rc = set_pin(s, true);
            if rc != 0 {
                return Err(HwError::Errno(rc));
            }
            b::wmb();
            frame.start(&mut regs)?;
            // Preserve sub-millisecond timing. Longer waits can be interrupted by signals.
            if frame.wait_us < 1000 {
                b::usleep_range_state(
                    frame.wait_us as usize,
                    frame.wait_us as usize + 100,
                    b::TASK_UNINTERRUPTIBLE,
                );
            } else if msleep_interruptible(frame.wait_us.div_ceil(1000)) != 0 {
                return Err(HwError::Errno(-(b::EINTR as i32)));
            }
            Ok(())
        });
        // Always quiesce the channel before unmapping DMA, including interruption.
        let stop = frame.stop(&mut regs);
        let _ = set_pin(s, false);
        let _ = clocks(s, false);
        result.and(stop)
    }
}
unsafe extern "C" fn ioctl(file: *mut b::file, cmd: u32, arg: usize) -> isize {
    access(file, |s| unsafe {
        let mut value = 0_u32;
        match cmd {
            IOC_SOLUTION => {
                value = 1;
                if b::copy_to_user(arg as *mut c_void, (&value as *const u32).cast(), 4) != 0 {
                    EFAULT
                } else {
                    0
                }
            }
            IOC_FREQ | IOC_DUTY | IOC_LED => {
                if b::copy_from_user((&mut value as *mut u32).cast(), arg as *const c_void, 4) != 0
                {
                    return EFAULT;
                }
                match cmd {
                    IOC_FREQ | IOC_DUTY => s.config.configure(cmd, value).map_or(EINVAL, |()| 0),
                    _ => set_pin(s, value & 0xf != 0) as isize,
                }
            }
            _ => ENOTTY,
        }
    })
}

unsafe extern "C" fn probe(pdev: *mut b::platform_device) -> i32 {
    let dev = unsafe { &raw mut (*pdev).dev };
    let rc = unsafe { b::dma_set_coherent_mask(dev, 0xffff_ffff) };
    if rc != 0 {
        return rc;
    }
    let res = unsafe { platform::platform_get_resource(pdev, b::IORESOURCE_MEM, 0) };
    if res.is_null()
        || unsafe { (*res).end.checked_sub((*res).start) }.is_none_or(|n| n < (WINDOW - 1) as _)
    {
        return EINVAL as i32;
    }
    let regs = unsafe { platform::devm_platform_ioremap_resource(pdev, 0) };
    if unsafe { b::IS_ERR(regs) } {
        return unsafe { b::PTR_ERR(regs) } as i32;
    }
    let hclk = unsafe { clk::devm_clk_get(dev, c"hclk".as_ptr()) };
    let pwmclk = unsafe { clk::devm_clk_get(dev, c"pwm1".as_ptr()) };
    let mainclk = unsafe { clk::devm_clk_get(dev, c"main".as_ptr()) };
    for clock in [hclk, pwmclk, mainclk] {
        if unsafe { b::IS_ERR(clock.cast()) } {
            return unsafe { b::PTR_ERR(clock.cast()) } as i32;
        }
    }
    let pinctrl = unsafe { devm_pinctrl_get(dev) };
    if unsafe { b::IS_ERR(pinctrl) } {
        return unsafe { b::PTR_ERR(pinctrl) } as i32;
    }
    let idle = unsafe { pinctrl_lookup_state(pinctrl, c"default".as_ptr()) };
    let active = unsafe { pinctrl_lookup_state(pinctrl, c"active".as_ptr()) };
    if unsafe { b::IS_ERR(idle) } {
        return unsafe { b::PTR_ERR(idle) } as i32;
    }
    if unsafe { b::IS_ERR(active) } {
        return unsafe { b::PTR_ERR(active) } as i32;
    }
    let state = unsafe {
        platform::devm_kzalloc(dev, core::mem::size_of::<State>(), b::GFP_KERNEL).cast::<State>()
    };
    if state.is_null() {
        return -(b::ENOMEM as i32);
    }
    unsafe {
        state.write(State {
            dev,
            regs: regs.cast(),
            hclk,
            pwmclk,
            mainclk,
            pinctrl,
            idle,
            active,
            config: Config::default(),
            owner: ptr::null_mut(),
        });
    }
    let rc = unsafe { set_pin(&*state, false) };
    if rc != 0 {
        return rc;
    }
    unsafe {
        platform::platform_set_drvdata(pdev, state.cast());
        let busy = LOCK.with(|| {
            if !STATE.ptr().read().is_null() {
                return true;
            }
            STATE.ptr().write(state);
            false
        });
        if busy {
            return -(b::EBUSY as i32);
        }
    }
    unsafe {
        let rc = MISC.register(dev);
        if rc != 0 {
            LOCK.with(|| STATE.ptr().write(ptr::null_mut()));
        }
        rc
    }
}

unsafe extern "C" fn remove(_pdev: *mut b::platform_device) {
    unsafe {
        MISC.unregister();
        LOCK.with(|| {
            let s = STATE.ptr().replace(ptr::null_mut());
            let _ = set_pin(&*s, false);
        });
    }
}

impl kernel::Module for ChopinIrtx {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LOCK.init(LOCK_NAME);
            MISC.init_ops(
                owner.as_ptr(),
                c"irtx",
                Operations {
                    read: Some(read_user),
                    write: Some(write_user),
                    open: Some(open),
                    release: Some(release),
                    ioctl: Some(ioctl),
                    compat_ioctl: Some(ioctl),
                    ..Operations::default()
                },
            );

            let rc = DRIVER.register(
                owner.as_ptr(),
                c"chopin-irtx",
                MATCHES.as_ptr(),
                probe,
                Some(remove),
            );
            error::to_result(rc)?;
        }
        Ok(Self)
    }
}

impl Drop for ChopinIrtx {
    fn drop(&mut self) {
        unsafe {
            DRIVER.unregister();
        }
    }
}
