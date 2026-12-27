// SPDX-License-Identifier: GPL-2.0-only
//! Userspace SPI transport and power control for the Chopin ST54 eSE.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
#[path = "../../hw/src/st54spi.rs"]
pub mod st54spi;

use core::{
    ffi::{c_char, c_void},
    ptr,
};
use kernel::{bindings as b, prelude::*};
use kmi::{
    gpio, misc, platform,
    spi::{self, spi_device, spi_driver},
    sync::{Mutex, Storage},
};

struct ChopinSt54;

module! {
    type: ChopinSt54,
    name: "chopin_st54spi",
    authors: ["Chopin"],
    description: "ST54 eSE SPI transport",
    license: "GPL",
    alias: [
        "of:N*T*Cst,st54spi",
        "of:N*T*Cst,st54spiC*",
        "of:N*T*Cxiaomi,chopin-st54spi",
        "of:N*T*Cxiaomi,chopin-st54spiC*",
    ],
}

use st54spi::*;
const EFAULT: isize = -(b::EFAULT as isize);
const EMSGSIZE: isize = -(b::EMSGSIZE as isize);
const ENODEV: isize = -(b::ENODEV as isize);
// A devres prefix can shift the allocation. Reserve padding so neither DMA
// buffer shares a cache line with CPU-written metadata.
struct Buffer([u8; BUFSIZE + 127]);
impl Buffer {
    fn data(&mut self) -> *mut u8 {
        let base = self.0.as_mut_ptr();
        base.wrapping_add(base.align_offset(128))
    }
}
struct State {
    spi: *mut spi_device,
    clock: *mut b::clk,
    reset: *mut b::gpio_desc,
    pinctrl: *mut c_void,
    pins_idle: *mut c_void,
    pins_spi: *mut c_void,
    tx: Buffer,
    rx: Buffer,
    descriptors: [[u64; 4]; MAX_XFERS],
    xfer_scratch: [core::mem::MaybeUninit<spi::spi_transfer>; MAX_XFERS],
    speed: u32,
    bits: u8,
    power: Power,
}

static DRIVER: Storage<spi_driver> = Storage::zeroed();
static MISC: misc::Misc = misc::Misc::new();
static MATCHES: kmi::platform::Matches<3> =
    kmi::platform::Matches::new([c"st,st54spi", c"xiaomi,chopin-st54spi", c""]);
static STATE: Storage<*mut State> = Storage::zeroed();
static GENERATION: Storage<usize> = Storage::zeroed();
static IO_LOCK: Mutex = Mutex::new();
static IO_LOCK_NAME: &core::ffi::CStr = c"chopin_st54spi_io";

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn devm_pinctrl_get(dev: *mut b::device) -> *mut c_void;
    fn pinctrl_lookup_state(pinctrl: *mut c_void, name: *const c_char) -> *mut c_void;
    fn pinctrl_select_state(pinctrl: *mut c_void, state: *mut c_void) -> i32;
}

// File data holds only a binding generation. Old descriptors never dereference
// devres after unbind, even if the allocator recycles the same address.
fn access(file: *mut b::file, f: impl FnOnce(*mut State) -> isize) -> isize {
    unsafe {
        IO_LOCK.with(|| {
            let state = STATE.ptr().read();
            if state.is_null() || (*file).private_data as usize != GENERATION.ptr().read() {
                return ENODEV;
            }
            f(state)
        })
    }
}
unsafe fn single(file: *mut b::file, tx: u64, rx: u64, count: usize) -> isize {
    if count == 0 || count > BUFSIZE {
        return EMSGSIZE;
    }
    if tx == 0 && rx == 0 {
        return EFAULT;
    }
    access(file, |s| unsafe {
        (*s).descriptors[0] = [tx, rx, count as u64, 0];
        message(s, 1)
    })
}
unsafe extern "C" fn read(
    file: *mut b::file,
    out: *mut c_char,
    count: usize,
    _: *mut b::loff_t,
) -> isize {
    unsafe { single(file, 0, out as u64, count) }
}
unsafe extern "C" fn write(
    file: *mut b::file,
    input: *const c_char,
    count: usize,
    _: *mut b::loff_t,
) -> isize {
    unsafe { single(file, input as u64, 0, count) }
}
unsafe fn user_read<T: Copy>(arg: usize, value: &T) -> isize {
    unsafe {
        if b::copy_to_user(
            arg as *mut c_void,
            (value as *const T).cast(),
            core::mem::size_of::<T>(),
        ) != 0
        {
            EFAULT
        } else {
            0
        }
    }
}

unsafe fn user_write<T: Copy>(arg: usize, value: &mut T) -> Result<(), isize> {
    unsafe {
        if b::copy_from_user(
            (value as *mut T).cast(),
            arg as *const c_void,
            core::mem::size_of::<T>(),
        ) != 0
        {
            Err(EFAULT)
        } else {
            Ok(())
        }
    }
}

struct Sleep;
impl hw_traits::Delay for Sleep {
    fn delay_us(&mut self, us: u32) {
        unsafe { b::usleep_range_state(us as usize, us as usize + 1000, b::TASK_UNINTERRUPTIBLE) }
    }
}
// IO_LOCK pins all devres handles until the transition is complete.
unsafe fn power(state: *mut State, request: Request) -> i32 {
    unsafe {
        let State {
            power,
            pinctrl,
            pins_spi,
            pins_idle,
            clock,
            reset,
            ..
        } = &mut *state;
        power.apply(
            request,
            |on| pinctrl_select_state(*pinctrl, if on { *pins_spi } else { *pins_idle }),
            |on| gpio::gpiod_direction_output(*reset, i32::from(on)),
            |on| {
                if on {
                    b::clk_prepare_enable(*clock)
                } else {
                    b::clk_disable_unprepare(*clock);
                    0
                }
            },
            &mut Sleep,
        )
    }
}
unsafe fn message(state: *mut State, count: usize) -> isize {
    if count == 0 {
        return 0;
    }
    unsafe {
        if !(*state).power.communicating() {
            return -(b::ESHUTDOWN as isize);
        }
        // IO_LOCK pins the live allocation, message list and buffers until spi_sync returns.
        let mut plan = Message::default();
        let mut msg = core::mem::MaybeUninit::<spi::spi_message>::uninit();
        let msg = msg.as_mut_ptr();
        spi::spi_message_init(msg);
        let tx = (*state).tx.data();
        let rx = (*state).rx.data();
        let descriptors = &(*state).descriptors;
        let scratch = &mut (*state).xfer_scratch;
        for (raw, slot) in descriptors.iter().take(count).zip(scratch.iter_mut()) {
            let x = match plan.append(*raw, (*state).speed, (*state).bits) {
                Ok(x) => x,
                Err(e) => return e.to_errno() as isize,
            };
            let t = slot.as_mut_ptr();
            // Linux mutates DMA, SG, error and list fields. Initialize in place on
            // every submission, even after a failed or partially constructed message.
            t.write_bytes(0, 1);
            if x.tx != 0 {
                let dst = tx.add(x.tx_offset).cast();
                if b::copy_from_user(dst, x.tx as *const c_void, x.len) != 0 {
                    return EFAULT;
                }
                (*t).tx_buf = dst;
            }
            if x.rx != 0 {
                (*t).rx_buf = rx.add(x.rx_offset).cast();
            }
            (*t).len = x.len as u32;
            (*t).speed_hz = x.speed;
            (*t).bits_per_word = x.bits;
            (*t).flags = x.flags;
            (*t).delay.value = x.delay;
            (*t).word_delay.value = x.word_delay;
            spi::spi_message_add_tail(t, msg);
        }
        let rc = spi::spi_sync((*state).spi, msg);
        if rc < 0 {
            return completed(rc, plan.total());
        }
        if (*msg).actual_length as usize != plan.total() {
            return -(b::EIO as isize);
        }
        let mut offset = 0;
        for &[_, out, params, _] in descriptors.iter().take(count) {
            if out != 0 {
                let len = params as u32 as usize;
                if b::copy_to_user(out as *mut c_void, rx.add(offset).cast(), len) != 0 {
                    return EFAULT;
                }
                offset = offset.saturating_add(len);
            }
        }
        completed(rc, plan.total())
    }
}
unsafe extern "C" fn ioctl(file: *mut b::file, cmd: u32, arg: usize) -> isize {
    access(file, |state| unsafe {
        match cmd {
            SPI_IOC_RD_MODE => user_read(arg, &(((*(*state).spi).mode & SPI_MODE_MASK) as u8)),
            SPI_IOC_RD_MODE32 => user_read(arg, &((*(*state).spi).mode & SPI_MODE_MASK)),
            SPI_IOC_RD_LSB_FIRST => {
                user_read(arg, &(((*(*state).spi).mode & SPI_LSB_FIRST != 0) as u8))
            }
            SPI_IOC_RD_BITS_PER_WORD => user_read(arg, &(*state).bits),
            SPI_IOC_RD_MAX_SPEED_HZ => user_read(arg, &(*state).speed),
            SPI_IOC_WR_MODE
            | SPI_IOC_WR_MODE32
            | SPI_IOC_WR_LSB_FIRST
            | SPI_IOC_WR_BITS_PER_WORD
            | SPI_IOC_WR_MAX_SPEED_HZ => {
                let mut value = 0u32;
                if matches!(cmd, SPI_IOC_WR_MODE32 | SPI_IOC_WR_MAX_SPEED_HZ) {
                    if let Err(err) = user_write(arg, &mut value) {
                        return err;
                    }
                } else {
                    let mut byte = 0u8;
                    if let Err(err) = user_write(arg, &mut byte) {
                        return err;
                    }
                    value = u32::from(byte);
                }
                let spi = (*state).spi;
                let old = Settings {
                    mode: (*spi).mode,
                    bits: (*state).bits,
                    speed: (*state).speed,
                };
                let mut settings = old;
                let maximum = (*spi).max_speed_hz;
                let rc = settings.configure(cmd, value, maximum, |next| {
                    (*spi).mode = next.mode;
                    (*spi).bits_per_word = next.bits;
                    if cmd == SPI_IOC_WR_MAX_SPEED_HZ {
                        (*spi).max_speed_hz = next.speed;
                    }
                    let rc = spi::spi_setup(spi);
                    (*spi).max_speed_hz = maximum;
                    if rc != 0 {
                        (*spi).mode = old.mode;
                        (*spi).bits_per_word = old.bits;
                    }
                    rc
                });
                (*state).bits = settings.bits;
                (*state).speed = settings.speed;
                rc as isize
            }
            ST54SPI_IOC_RD_POWER => user_read(arg, &u32::from((*state).power.powered())),
            ST54SPI_IOC_WR_POWER => {
                let mut value = 0u32;
                if let Err(e) = user_write(arg, &mut value) {
                    return e;
                }
                power(state, Request::Hold(value != 0)) as isize
            }
            _ => {
                let count = match message_count(cmd) {
                    Ok(n) => n,
                    Err(e) => return e.to_errno() as isize,
                };
                if count > MAX_XFERS {
                    return EMSGSIZE;
                }
                if b::copy_from_user(
                    (*state).descriptors.as_mut_ptr().cast(),
                    arg as *const c_void,
                    count * 32,
                ) != 0
                {
                    return EFAULT;
                }
                message(state, count)
            }
        }
    })
}
unsafe extern "C" fn open(_: *mut b::inode, file: *mut b::file) -> i32 {
    unsafe {
        IO_LOCK.with(|| {
            let state = STATE.ptr().read();
            if state.is_null() {
                return ENODEV as i32;
            }
            (*file).private_data = GENERATION.ptr().read() as *mut c_void;
            power(state, Request::Open)
        })
    }
}
unsafe extern "C" fn release(_: *mut b::inode, file: *mut b::file) -> i32 {
    access(file, |s| unsafe { power(s, Request::Close) as isize }) as i32
}
unsafe extern "C" fn put_clock(data: *mut c_void) {
    unsafe { b::clk_put(data.cast()) };
}
unsafe extern "C" fn probe(spi_device: *mut spi_device) -> i32 {
    unsafe {
        let dev = &raw mut (*spi_device).dev;
        let state = platform::devm_kzalloc(dev, core::mem::size_of::<State>(), b::GFP_KERNEL)
            .cast::<State>();
        if state.is_null() {
            return -(b::ENOMEM as i32);
        }
        let reset =
            gpio::devm_gpiod_get_optional(dev, c"power_nreset-std".as_ptr(), gpio::GPIOD_OUT_LOW);
        if b::IS_ERR(reset.cast()) {
            return b::PTR_ERR(reset.cast()) as i32;
        }
        // A missing optional descriptor cannot power the board's ST54H.
        if reset.is_null() {
            return ENODEV as i32;
        }
        let speed = if (*spi_device).max_speed_hz == 0 {
            5_000_000
        } else {
            (*spi_device).max_speed_hz
        };
        (*spi_device).bits_per_word = 8;
        let pinctrl = devm_pinctrl_get(dev);
        if b::IS_ERR(pinctrl) {
            return b::PTR_ERR(pinctrl) as i32;
        }
        let pins_idle = pinctrl_lookup_state(pinctrl, c"pinctrl_state_mode_idle".as_ptr());
        if b::IS_ERR(pins_idle) {
            return b::PTR_ERR(pins_idle) as i32;
        }
        let pins_spi = pinctrl_lookup_state(pinctrl, c"pinctrl_state_mode_spi".as_ptr());
        if b::IS_ERR(pins_spi) {
            return b::PTR_ERR(pins_spi) as i32;
        }
        let rc = pinctrl_select_state(pinctrl, pins_idle);
        if rc < 0 {
            return rc;
        }
        // SPI core parents the peripheral to the controller class device.
        // Its platform parent owns the existing spi-clk DT specifier.
        // Bind the extra vote to this child so unbind releases it first.
        let controller = (*dev).parent;
        if controller.is_null() || (*controller).parent.is_null() {
            return ENODEV as i32;
        }
        let clock = b::clk_get((*controller).parent, c"spi-clk".as_ptr());
        if b::IS_ERR(clock.cast()) {
            return b::PTR_ERR(clock.cast()) as i32;
        }
        let rc = b::__devm_add_action(dev, Some(put_clock), clock.cast(), c"st54_spi_clk".as_ptr());
        if rc != 0 {
            b::clk_put(clock);
            return rc;
        }
        (*state).clock = clock;
        (*state).power = Power::default();
        (*state).spi = spi_device;
        (*state).reset = reset;
        (*state).pinctrl = pinctrl;
        (*state).pins_idle = pins_idle;
        (*state).pins_spi = pins_spi;
        (*state).speed = speed;
        (*state).bits = 8;
        spi::spi_set_drvdata(spi_device, state.cast());
        let rc = IO_LOCK.with(|| {
            if !STATE.ptr().read().is_null() {
                return -(b::EBUSY as i32);
            }
            GENERATION
                .ptr()
                .write(GENERATION.ptr().read().wrapping_add(1));
            STATE.ptr().write(state);
            0
        });
        if rc != 0 {
            return rc;
        }
        let rc = MISC.register(dev);
        if rc != 0 {
            IO_LOCK.with(|| STATE.ptr().write(ptr::null_mut()));
        }
        rc
    }
}
unsafe extern "C" fn remove(_: *mut spi_device) {
    unsafe {
        MISC.unregister();
        IO_LOCK.with(|| {
            let state = STATE.ptr().replace(ptr::null_mut());
            if !state.is_null() {
                let rc = power(state, Request::Remove);
                if rc < 0 {
                    pr_warn!("ST54H power off failed ({})\n", rc);
                }
            }
        });
    }
}
impl kernel::Module for ChopinSt54 {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            IO_LOCK.init(IO_LOCK_NAME);
            MISC.init_ops(
                owner.as_ptr(),
                c"st54spi",
                misc::Operations {
                    read: Some(read),
                    write: Some(write),
                    open: Some(open),
                    release: Some(release),
                    ioctl: Some(ioctl),
                    compat_ioctl: Some(ioctl),
                    ..misc::Operations::default()
                },
            );

            let driver = DRIVER.ptr();
            (*driver).probe = Some(probe);
            (*driver).remove = Some(remove);
            (*driver).driver.name = c"chopin-st54spi".as_ptr();
            (*driver).driver.of_match_table = MATCHES.as_ptr();
            let result = spi::__spi_register_driver(owner.as_ptr(), driver);
            if result < 0 {
                return Err(kernel::error::Error::from_errno(result));
            }
        }
        Ok(Self)
    }
}

impl Drop for ChopinSt54 {
    fn drop(&mut self) {
        unsafe {
            spi::spi_unregister_driver(DRIVER.ptr());
        }
    }
}
