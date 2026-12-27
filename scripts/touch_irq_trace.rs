// SPDX-License-Identifier: GPL-2.0-only
//! Run with test_p0.py. Production panel methods run against instrumented IRQ,
//! lock, SPI and input boundaries. No Linux device or real timer is involved.
#![deny(unsafe_op_in_unsafe_fn)]
use chopin_hw::{
    hw_traits::{self, Delay, HwError, HwResult, SpiBus},
    touch,
};
use std::{
    cell::RefCell,
    ptr,
    sync::atomic::{AtomicBool, Ordering::SeqCst},
};
thread_local! { static EVENTS: RefCell<Vec<u32>>=const {RefCell::new(Vec::new())}; }
fn event(n: u32) {
    EVENTS.with_borrow_mut(|v| v.push(n));
}
fn trace() -> Vec<u32> {
    EVENTS.take()
}
fn now_ms() -> u64 {
    700
}
static MASK: AtomicBool = AtomicBool::new(false);
static VOTE: AtomicBool = AtomicBool::new(false);
static FAIL_ARM: AtomicBool = AtomicBool::new(false);
struct Lock(AtomicBool);
static LOCK: Lock = Lock(AtomicBool::new(false));
static TRANSITION: Lock = Lock(AtomicBool::new(false));
impl Lock {
    unsafe fn with<T>(&self, f: impl FnOnce() -> T) -> T {
        assert!(!self.0.swap(true, SeqCst));
        let value = f();
        assert!(self.0.swap(false, SeqCst));
        value
    }
}
mod irq {
    use super::*;
    pub unsafe fn disable_irq_nosync(_: u32) {
        assert!(!MASK.swap(true, SeqCst));
        event(1);
    }
    pub unsafe fn enable_irq(_: u32) {
        assert!(MASK.swap(false, SeqCst));
        event(8);
    }
    pub fn synchronize(_: u32) {
        assert!(!LOCK.0.load(SeqCst) && MASK.load(SeqCst) && TRANSITION.0.load(SeqCst));
        event(2);
    }
    pub unsafe fn enable_irq_wake(_: u32) -> i32 {
        event(6);
        if FAIL_ARM.load(SeqCst) {
            return -5;
        }
        assert!(!VOTE.swap(true, SeqCst));
        0
    }
    pub unsafe fn disable_irq_wake(_: u32) -> i32 {
        assert!(VOTE.swap(false, SeqCst));
        event(9);
        0
    }
}
struct Power {
    wakeup: *mut u8,
}
struct Device {
    power: Power,
}
struct Spi {
    irq: i32,
    dev: Device,
}
mod b {
    use super::*;
    pub unsafe fn msleep(ms: u32) {
        event(ms);
    }
    pub unsafe fn pm_wakeup_dev_event(_: *mut Device, ms: u32, hard: bool) {
        assert!(!hard && ms == 5000);
        event(ms);
    }
}
mod sysfs {
    pub struct Attr;
    pub static DEVICE: Attr = Attr;
    impl Attr {
        pub unsafe fn notify(&self, _: &std::ffi::CStr) {}
    }
}
mod input {
    use super::*;
    pub unsafe fn input_report_key(_: (), key: u32, down: i32) {
        assert_eq!(key, 143);
        event(100 + down as u32);
    }
    pub unsafe fn input_sync(_: ()) {
        event(102);
    }
}
const KEY_WAKEUP: u32 = 143;
mod kmi {
    pub mod profile {
        pub const LAB: bool = false;
        macro_rules! lab_info {
            ($($arg:tt)*) => {};
        }
        pub(crate) use lab_info;
    }
}
mod frame {
    use super::*;
    pub unsafe fn release(_: &Panel) {
        event(3);
    }
    include!(concat!(env!("TRACE_DIR"), "/report.rs"));
}
struct Bus {
    spi: *mut Spi,
    fail: u32,
    packet: [u8; 65],
}
impl Delay for Bus {
    fn delay_us(&mut self, us: u32) {
        assert!(MASK.load(SeqCst));
        event(us);
    }
}
impl SpiBus for Bus {
    fn transfer(&mut self, tx: &[u8], rx: &mut [u8]) -> HwResult {
        assert!(LOCK.0.load(SeqCst));
        if tx.len() == 67 {
            assert!(!MASK.load(SeqCst));
            rx[2..].copy_from_slice(&self.packet);
            return Ok(());
        }
        assert!(MASK.load(SeqCst) && TRANSITION.0.load(SeqCst));
        let n = match tx {
            [255, 4, 90] => 4,
            [96, 0, 0] => {
                rx[2] = 0xa1;
                5
            }
            [0xd0, 19] => 19,
            [0xd0, 17] => 17,
            [80, 0, 0, 0] => 7,
            [0xd0, 116] => 116,
            _ => panic!(),
        };
        event(n);
        if self.fail == n {
            Err(HwError::Io)
        } else {
            Ok(())
        }
    }
}
struct Panel {
    bus: Bus,
    display: touch::Display,
    chip: touch::Controller,
    modes: [i32; 20],
    irq_disabled: bool,
    wake_armed: bool,
    ready: bool,
    stale_at: u64,
    next_log: u64,
    input: (),
}
struct State {
    panel: Panel,
}
struct Storage;
static STATE: Storage = Storage;
static mut SLOT: *mut State = ptr::null_mut();
impl Storage {
    fn ptr(&self) -> *mut *mut State {
        &raw mut SLOT
    }
}
unsafe fn queue_resume(_: *mut State) {
    panic!("unexpected queue");
}
include!(concat!(env!("TRACE_DIR"), "/transition.rs"));

#[test]
fn gesture_entry_trace() {
    let mut spi = Spi {
        irq: 35,
        dev: Device {
            power: Power {
                wakeup: ptr::dangling_mut(),
            },
        },
    };
    for fail in [0, 5, 19, 6, 7] {
        let mut st = State {
            panel: Panel {
                bus: Bus {
                    spi: &mut spi,
                    fail,
                    packet: [0x77; 65],
                },
                display: touch::Display::default(),
                chip: touch::Controller::default(),
                modes: [0; 20],
                irq_disabled: false,
                wake_armed: false,
                ready: true,
                stale_at: 0,
                next_log: 0,
                input: (),
            },
        };
        st.panel.display.on = true;
        st.panel.display.configure_palm(b"1", |_| Ok(())).unwrap();
        st.panel.modes[14] = 1;
        MASK.store(false, SeqCst);
        FAIL_ARM.store(fail == 6, SeqCst);
        unsafe {
            SLOT = &raw mut st;
            bus_display(false, 1, false);
            event(99); // DRM Sleep-In can start only after the callback returns
            let steps = trace();
            if fail != 0 {
                assert!(steps.ends_with(&[4, 17, 99]) && !steps.contains(&8));
                assert!(MASK.load(SeqCst) && !VOTE.load(SeqCst));
                continue;
            }
            assert_eq!(
                steps,
                [1, 2, 3, 4, 116, 35, 10000, 4, 5, 19, 6, 10000, 7, 10000, 4, 50000, 8, 99]
            );
            bus_display(false, 2, false);
            assert!(trace().is_empty());
            LOCK.with(|| frame::report(&mut st.panel));
            assert!(trace().is_empty());
            let mut tap = [0; 65];
            tap[0] = 15 << 3;
            tap[64] = 136;
            st.panel.bus.packet = tap;
            LOCK.with(|| frame::report(&mut st.panel));
            assert_eq!(trace(), [5000, 101, 102, 100, 102]);
            retention(false);
            assert_eq!(trace(), [1, 9]);
            assert!(!VOTE.load(SeqCst));
        }
    }
}
