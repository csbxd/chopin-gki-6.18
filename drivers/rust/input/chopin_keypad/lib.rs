// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 volume-key keypad aligned with stock 4.14 drivers/input/keyboard/mediatek/kpd.c.
#![deny(unsafe_op_in_unsafe_fn)]
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../hw/src/keypad.rs"]
pub mod keypad;
#[path = "../../kmi/mod.rs"]
mod kmi;

use core::ffi::c_void;
use kernel::{bindings as b, error, prelude::*};
use kmi::{input, irq, platform};

module! {
    type: ChopinKeypad,
    name: "chopin_keypad",
    authors: ["Chopin"],
    description: "Chopin MT6893 volume keypad",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-keypad", "of:N*T*Cxiaomi,chopin-keypadC*"],
}

struct ChopinKeypad;

use keypad::{Matrix, Scanner, KEYS};
struct ScanIo(*mut u8);
impl Scanner for ScanIo {
    fn read16(&mut self, r: usize) -> u16 {
        unsafe { b::readw(self.0.add(r).cast()) }
    }
    fn write16(&mut self, r: usize, v: u16) {
        unsafe { b::writew(v, self.0.add(r).cast()) }
    }
}
struct Sleep;
impl hw_traits::Delay for Sleep {
    fn delay_us(&mut self, us: u32) {
        unsafe { b::msleep(us.div_ceil(1000)) }
    }
}
struct Keypad {
    matrix: Matrix,
    base: *mut u8,
    input: *mut input::input_dev,
}

static DRIVER: platform::PlatformDriver = platform::PlatformDriver::new();
static MATCHES: platform::Matches<2> = platform::Matches::new([c"xiaomi,chopin-keypad", c""]);

unsafe extern "C" fn handler(_: i32, data: *mut c_void) -> b::irqreturn {
    unsafe {
        // IRQ core serializes this handler. The mapping outlives its devres IRQ.
        let k = &mut *data.cast::<Keypad>();
        k.matrix.scan(&mut ScanIo(k.base), |code, pressed| {
            input::input_report_key(k.input, code, i32::from(pressed))
        });
        input::input_sync(k.input);
    }
    b::irqreturn::IRQ_HANDLED
}

unsafe extern "C" fn probe(pdev: *mut b::platform_device) -> i32 {
    unsafe {
        let dev = &raw mut (*pdev).dev;
        let res = platform::platform_get_resource(pdev, b::IORESOURCE_MEM, 0);
        if res.is_null()
            || (*res)
                .end
                .checked_sub((*res).start)
                .is_none_or(|n| n < (keypad::WINDOW - 1) as _)
        {
            return -(b::EINVAL as i32);
        }
        let base = match error::from_err_ptr(platform::devm_platform_ioremap_resource(pdev, 0)) {
            Ok(ptr) => ptr,
            Err(err) => return err.to_errno(),
        };
        let irqno = b::platform_get_irq(pdev, 0);
        if irqno < 0 {
            return irqno;
        }
        let idev = input::devm_input_allocate_device(dev);
        if idev.is_null() {
            return -(b::ENOMEM as i32);
        }
        (*idev).name = c"mtk-kpd".as_ptr();
        (*idev).phys = c"chopin-keypad/input0".as_ptr();
        (*idev).id.bustype = 0x19; // BUS_HOST
        for key in KEYS {
            input::input_set_capability(idev, input::EV_KEY, key);
        }
        let rc = input::input_register_device(idev);
        if rc < 0 {
            return rc;
        }
        let k = platform::devm_kzalloc(dev, core::mem::size_of::<Keypad>(), b::GFP_KERNEL)
            .cast::<Keypad>();
        if k.is_null() {
            return -(b::ENOMEM as i32);
        }
        k.write(Keypad {
            matrix: Matrix::default(),
            base: base.cast(),
            input: idev,
        });
        Matrix::start(&mut ScanIo(base.cast()), &mut Sleep);
        handler(irqno, k.cast());
        irq::devm_request_irq(
            dev,
            irqno as u32,
            Some(handler),
            b::IRQF_TRIGGER_RISING as usize,
            c"chopin-keypad".as_ptr(),
            k.cast(),
        )
    }
}

impl kernel::Module for ChopinKeypad {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            error::to_result(DRIVER.register(
                owner.as_ptr(),
                c"chopin-keypad",
                MATCHES.as_ptr(),
                probe,
                None,
            ))?;
        }
        Ok(Self)
    }
}

impl Drop for ChopinKeypad {
    fn drop(&mut self) {
        unsafe { DRIVER.unregister() };
    }
}
