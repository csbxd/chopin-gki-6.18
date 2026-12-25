// SPDX-License-Identifier: GPL-2.0-only
//! ST21 NFC I2C userspace transport, retaining the stock ST21 ioctl ABI.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
#[path = "../../hw/src/st21nfc.rs"]
pub mod st21nfc;

use core::{
    ffi::{c_char, c_void},
    ptr,
};
use kernel::{bindings as b, prelude::*};
use kmi::{
    gpio,
    i2c::{self, i2c_client, i2c_driver, i2c_msg},
    irq, misc,
    sync::{Mutex, Storage},
};

struct ChopinSt21;

module! {
    type: ChopinSt21,
    name: "chopin_st21nfc",
    authors: ["Chopin"],
    description: "ST21 NFC transport",
    license: "GPL",
    alias: [
        "of:N*T*Cxiaomi,chopin-st21nfc",
        "of:N*T*Cxiaomi,chopin-st21nfcC*",
    ],
}

use hw_traits::{Delay, HwError, HwResult, I2cBus};
use st21nfc::{Command, ReadyIrq, MAX};
const ENODEV: isize = -(b::ENODEV as isize);
const EFAULT: isize = -(b::EFAULT as isize);
static DRIVER: Storage<i2c_driver> = Storage::zeroed();
static STATE: Storage<*mut State> = Storage::zeroed();
static MISC: misc::Misc = misc::Misc::new();
static IO_LOCK: Mutex = Mutex::new();
// poll entries can outlive unbind. Keep the wait head pinned until module exit.
static WAIT: Storage<b::wait_queue_head_t> = Storage::zeroed();
static KEY: Storage<b::lock_class_key> = Storage::zeroed();
static MATCHES: kmi::platform::Matches<2> =
    kmi::platform::Matches::new([c"xiaomi,chopin-st21nfc", c""]);
struct State {
    client: *mut i2c_client,
    ready: *mut b::gpio_desc,
    reset: *mut b::gpio_desc,
    irq: u32,
    trigger: u32,
    line: ReadyIrq,
    wake: st21nfc::Wake,
    owner: *mut b::file,
    frame: [u8; MAX],
}
struct Bus(*mut i2c_client);
impl I2cBus for Bus {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        let (flags, buf, len) = if tx.is_empty() {
            (1, rx.as_mut_ptr(), rx.len())
        } else {
            (0, tx.as_ptr().cast_mut(), tx.len())
        };
        let mut msg = i2c_msg {
            addr,
            flags,
            buf,
            len: len as u16,
        };
        match unsafe { i2c::i2c_transfer((*self.0).adapter, &mut msg, 1) } {
            1 => Ok(()),
            n if n < 0 => Err(HwError::Errno(n)),
            _ => Err(HwError::Io),
        }
    }
}
struct Sleep;
impl Delay for Sleep {
    fn delay_us(&mut self, us: u32) {
        unsafe {
            if us == 10000 {
                b::usleep_range_state(10000, 11000, b::TASK_UNINTERRUPTIBLE)
            } else {
                b::msleep(us / 1000)
            }
        }
    }
}
fn access(file: *mut b::file, f: impl FnOnce(*mut State) -> isize) -> isize {
    unsafe {
        IO_LOCK.with(|| {
            let s = STATE.ptr().read();
            if s.is_null() || (*s).owner != file {
                return ENODEV;
            }
            f(s)
        })
    }
}
unsafe fn mask(s: *mut State) {
    unsafe {
        if (*s).line.mask() {
            irq::disable_irq_nosync((*s).irq)
        }
    }
}
unsafe extern "C" fn rd(
    file: *mut b::file,
    out: *mut c_char,
    count: usize,
    _: *mut b::loff_t,
) -> isize {
    if count == 0 {
        return 0;
    }
    access(file, |s| unsafe {
        let ready = gpio::gpiod_get_value((*s).ready);
        if ready < 0 {
            return ready as isize;
        }
        if ready > 0 {
            mask(s)
        }
        let frame = &mut (*s).frame;
        let Some(buf) = frame.get_mut(..count.min(MAX)) else {
            return -(b::EIO as isize);
        };
        if let Err(e) = st21nfc::receive(&mut Bus((*s).client), ready != 0, buf) {
            return e.to_errno() as isize;
        }
        if b::copy_to_user(out.cast(), buf.as_ptr().cast(), buf.len()) != 0 {
            EFAULT
        } else {
            buf.len() as isize
        }
    })
}
unsafe extern "C" fn wr(
    file: *mut b::file,
    input: *const c_char,
    count: usize,
    _: *mut b::loff_t,
) -> isize {
    if count == 0 {
        return 0;
    }
    access(file, |s| unsafe {
        let frame = &mut (*s).frame;
        let Some(buf) = frame.get_mut(..count) else {
            return -(b::EMSGSIZE as isize);
        };
        if b::copy_from_user(buf.as_mut_ptr().cast(), input.cast(), count) != 0 {
            return EFAULT;
        }
        st21nfc::send(&mut Bus((*s).client), buf)
            .map_or_else(|e| e.to_errno() as isize, |()| count as isize)
    })
}
unsafe extern "C" fn poll(file: *mut b::file, table: *mut b::poll_table_struct) -> b::__poll_t {
    unsafe { b::poll_wait(file, WAIT.ptr(), table) };
    let rc = access(file, |s| unsafe {
        (*s).line.poll(
            || gpio::gpiod_get_value((*s).ready),
            |on| {
                if on {
                    irq::enable_irq((*s).irq)
                } else {
                    irq::disable_irq_nosync((*s).irq)
                }
            },
        ) as isize
    });
    match rc {
        ENODEV => (b::POLLERR | b::POLLHUP) as _,
        0 => 0,
        n if n < 0 => b::POLLERR as _,
        _ => (b::POLLIN | b::POLLRDNORM) as _,
    }
}
unsafe extern "C" fn irq_handler(_: i32, data: *mut c_void) -> b::irqreturn {
    unsafe {
        mask(data.cast());
        b::__wake_up(
            WAIT.ptr(),
            b::TASK_INTERRUPTIBLE,
            1,
            (b::POLLIN | b::POLLRDNORM) as *mut c_void,
        );
    }
    b::irqreturn::IRQ_HANDLED
}
unsafe extern "C" fn ioctl(file: *mut b::file, cmd: u32, arg: usize) -> isize {
    access(file, |s| unsafe {
        let set = |v: bool| gpio::gpiod_set_value((*s).reset, i32::from(v));
        match st21nfc::decode(cmd) {
            Some(Command::Ready) => gpio::gpiod_get_value((*s).ready) as isize,
            Some(Command::Reset) => {
                mask(s);
                st21nfc::reset(set, &mut Sleep);
                0
            }
            Some(Command::Trigger(edge)) => {
                let trigger = if edge {
                    b::IRQ_TYPE_EDGE_RISING
                } else {
                    b::IRQ_TYPE_LEVEL_HIGH
                };
                if trigger == (*s).trigger {
                    return 0;
                }
                mask(s);
                irq::synchronize((*s).irq);
                let rc = b::irq_set_irq_type((*s).irq, trigger);
                if rc == 0 {
                    (*s).trigger = trigger
                }
                rc as isize
            }
            Some(Command::Get) => (*s).trigger as isize,
            Some(Command::Recovery) => {
                mask(s);
                irq::synchronize((*s).irq);
                st21nfc::recover(
                    set,
                    |v| {
                        let rc = match v {
                            Some(out) => gpio::gpiod_direction_output((*s).ready, i32::from(out)),
                            None => gpio::gpiod_direction_input((*s).ready),
                        };
                        if rc == 0 {
                            Ok(())
                        } else {
                            Err(HwError::Errno(rc))
                        }
                    },
                    &mut Sleep,
                )
                .map_or_else(|e| e.to_errno() as isize, |()| 0)
            }
            Some(Command::Notify) => {
                let mut v = 0u32;
                if b::copy_from_user((&raw mut v).cast(), arg as *const c_void, 4) != 0 {
                    EFAULT
                } else {
                    0
                }
            }
            None => -(b::ENOTTY as isize),
        }
    })
}
unsafe extern "C" fn open(_: *mut b::inode, file: *mut b::file) -> i32 {
    unsafe {
        IO_LOCK.with(|| {
            let s = STATE.ptr().read();
            if s.is_null() {
                return ENODEV as i32;
            }
            if !(*s).owner.is_null() {
                return -(b::EBUSY as i32);
            }
            (*s).owner = file;
            0
        })
    }
}
unsafe extern "C" fn release(_: *mut b::inode, file: *mut b::file) -> i32 {
    access(file, |s| unsafe {
        mask(s);
        (*s).frame.fill(0);
        (*s).owner = ptr::null_mut();
        0
    });
    0
}
unsafe fn wake(s: *mut State, sleep: bool) -> i32 {
    unsafe {
        if s.is_null() {
            return ENODEV as i32;
        }
        let irqno = (*s).irq;
        (*s).wake.update(sleep, &(*s).line, |on| {
            if on {
                irq::enable_irq_wake(irqno)
            } else {
                irq::disable_irq_wake(irqno)
            }
        })
    }
}
unsafe extern "C" fn suspend(_: *mut b::device) -> i32 {
    unsafe { IO_LOCK.with(|| wake(STATE.ptr().read(), true)) }
}
unsafe extern "C" fn resume(_: *mut b::device) -> i32 {
    unsafe { IO_LOCK.with(|| wake(STATE.ptr().read(), false)) }
}
static PM: b::dev_pm_ops = b::dev_pm_ops {
    suspend: Some(suspend),
    resume: Some(resume),
    ..unsafe { core::mem::zeroed() }
};
unsafe extern "C" fn probe(client: *mut i2c_client) -> i32 {
    unsafe {
        let dev = &raw mut (*client).dev;
        if (*client).addr != st21nfc::ADDR || (*client).irq <= 0 {
            return -(b::EINVAL as i32);
        }
        let ready = gpio::devm_gpiod_get(dev, c"irq".as_ptr(), gpio::GPIOD_IN);
        if b::IS_ERR(ready.cast()) {
            return b::PTR_ERR(ready.cast()) as i32;
        }
        let reset = gpio::devm_gpiod_get(dev, c"reset".as_ptr(), gpio::GPIOD_OUT_HIGH);
        if b::IS_ERR(reset.cast()) {
            return b::PTR_ERR(reset.cast()) as i32;
        }
        let clkreq = gpio::devm_gpiod_get_optional(dev, c"clkreq".as_ptr(), gpio::GPIOD_IN);
        if b::IS_ERR(clkreq.cast()) {
            return b::PTR_ERR(clkreq.cast()) as i32;
        }

        let state = kmi::platform::devm_kzalloc(dev, core::mem::size_of::<State>(), b::GFP_KERNEL)
            .cast::<State>();
        if state.is_null() {
            return -(b::ENOMEM as i32);
        }
        state.write(State {
            client,
            ready,
            reset,
            irq: (*client).irq as u32,
            trigger: b::IRQ_TYPE_LEVEL_HIGH,
            line: ReadyIrq::default(),
            wake: st21nfc::Wake::default(),
            owner: ptr::null_mut(),
            frame: [0; MAX],
        });
        i2c::i2c_set_clientdata(client, state.cast());
        let result = irq::devm_request_irq(
            dev,
            (*client).irq as u32,
            Some(irq_handler),
            (b::IRQF_TRIGGER_HIGH | b::IRQF_NO_AUTOEN) as usize,
            c"chopin-st21".as_ptr(),
            state.cast(),
        );
        if result < 0 {
            return result;
        }

        if IO_LOCK.with(|| {
            if !STATE.ptr().read().is_null() {
                return true;
            }
            STATE.ptr().write(state);
            false
        }) {
            return -(b::EBUSY as i32);
        }
        let rc = MISC.register(dev);
        if rc != 0 {
            IO_LOCK.with(|| STATE.ptr().write(ptr::null_mut()));
        }
        rc
    }
}
unsafe extern "C" fn remove(_: *mut i2c_client) {
    unsafe {
        MISC.unregister();
        IO_LOCK.with(|| {
            let s = STATE.ptr().replace(ptr::null_mut());
            wake(s, false);
            mask(s);
            irq::synchronize((*s).irq);
        });
        b::__wake_up(
            WAIT.ptr(),
            b::TASK_INTERRUPTIBLE,
            0,
            (b::POLLERR | b::POLLHUP) as *mut c_void,
        );
    }
}
impl kernel::Module for ChopinSt21 {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            IO_LOCK.init(c"chopin_st21nfc_io");
            b::__init_waitqueue_head(WAIT.ptr(), c"chopin_st21nfc_wait".as_ptr(), KEY.ptr());
            MISC.init_ops(
                owner.as_ptr(),
                c"st21nfc",
                misc::Operations {
                    read: Some(rd),
                    write: Some(wr),
                    poll: Some(poll),
                    open: Some(open),
                    release: Some(release),
                    ioctl: Some(ioctl),
                    compat_ioctl: Some(ioctl),
                },
            );

            let driver = DRIVER.ptr();
            (*driver).probe = Some(probe);
            (*driver).remove = Some(remove);
            (*driver).driver.pm = &PM;
            (*driver).driver.name = c"chopin-st21nfc".as_ptr();
            (*driver).driver.of_match_table = MATCHES.as_ptr();
            let result = i2c::i2c_register_driver(owner.as_ptr(), driver);
            if result < 0 {
                return Err(kernel::error::Error::from_errno(result));
            }
        }
        Ok(Self)
    }
}

impl Drop for ChopinSt21 {
    fn drop(&mut self) {
        unsafe { i2c::i2c_del_driver(DRIVER.ptr()) }
    }
}
