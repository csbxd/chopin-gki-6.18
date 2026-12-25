// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 shared I2C controllers. AP transfers never disturb the CCU window.
//! The camera driver separately arms that window for firmware-triggered I/O.
#![deny(unsafe_op_in_unsafe_fn)]

mod ccu;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../hw/src/i2c_ap.rs"]
pub mod i2c_ap;
#[path = "../../kmi/mod.rs"]
mod kmi;

use core::{ffi::c_void, ptr};
use kernel::{bindings as b, prelude::*};
use kmi::{
    clk,
    ffi::Borrowed,
    i2c::{self, i2c_adapter, i2c_algorithm, i2c_msg},
    platform,
};

module! {
    type: ChopinI2cAp,
    name: "chopin_i2c_ap",
    authors: ["Chopin"],
    description: "MT6893 shared AP/CCU I2C masters",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-iic9-ap", "of:N*T*Cxiaomi,chopin-iic9-apC*",
            "of:N*T*Cxiaomi,chopin-camera-iic-ap", "of:N*T*Cxiaomi,chopin-camera-iic-apC*"],
}

struct ChopinI2cAp;
static MATCHES: platform::Matches<3> = platform::Matches::new([
    c"xiaomi,chopin-iic9-ap",
    c"xiaomi,chopin-camera-iic-ap",
    c"",
]);
static DRIVER: platform::PlatformDriver = platform::PlatformDriver::new();
static ALGORITHM: i2c_algorithm = i2c_algorithm {
    xfer: Some(transfer),
    xfer_atomic: None,
    smbus_xfer: None,
    smbus_xfer_atomic: None,
    functionality: Some(functionality),
};

use hw_traits::{Delay, HwError, HwResult, Mmio};
use i2c_ap::{Engine, Message, Messages, Timing, DMA_MASK, DMA_SIZE, WINDOW_SIZE};

struct Dma {
    regs: *mut c_void,
    buf: *mut u8,
    addr: u64,
    size: usize,
    clock: *mut b::clk,
}

struct Window {
    base: *mut c_void,
}

struct Controller {
    ap: Window,
    clock: *mut b::clk,
    dma: Dma,
    engine: Engine,
}

// Device-managed allocation pins both objects. The I2C core holds the adapter lock
// on entry to xfer. Only the private controller, never the live adapter, is borrowed.
struct Bus {
    adapter: i2c_adapter,
    controller: Controller,
    ccu: Ccu,
    ops: ccu::CcuOps,
}

unsafe extern "C" fn functionality(_: *mut i2c_adapter) -> u32 {
    const I2C_FUNC_I2C: u32 = 1;
    const SMBUS_BYTE: u32 = 0x0006_0000;
    const SMBUS_BYTE_DATA: u32 = 0x0018_0000;
    const SMBUS_WORD_DATA: u32 = 0x0060_0000;
    const SMBUS_I2C_BLOCK: u32 = 0x0c00_0000;
    I2C_FUNC_I2C | SMBUS_BYTE | SMBUS_BYTE_DATA | SMBUS_WORD_DATA | SMBUS_I2C_BLOCK
}

type Status<T = ()> = core::result::Result<T, i32>;
fn check(rc: i32) -> Status {
    if rc < 0 {
        Err(rc)
    } else {
        Ok(())
    }
}

// Ordered accesses to a dedicated, checked APDMA resource.
impl Mmio for Dma {
    fn read32(&mut self, off: usize) -> HwResult<u32> {
        Ok(unsafe { b::readl(self.regs.add(off)) })
    }
    fn write32(&mut self, off: usize, val: u32) -> HwResult {
        unsafe { b::writel(val, self.regs.add(off)) };
        Ok(())
    }
}
impl i2c_ap::Channel for Dma {
    fn addr(&self) -> u64 {
        self.addr
    }
    fn capacity(&self) -> usize {
        self.size
    }
    fn stage(&mut self, off: usize, bytes: &[u8]) -> HwResult {
        if off.checked_add(bytes.len()).is_none_or(|n| n > self.size) {
            return Err(HwError::Invalid);
        }
        unsafe { ptr::copy_nonoverlapping(bytes.as_ptr(), self.buf.add(off), bytes.len()) };
        Ok(())
    }
    fn received(&self, len: usize) -> HwResult<&[u8]> {
        if len > self.size {
            return Err(HwError::Invalid);
        }
        // The engine observed completion and DMA_EN clear with ordered reads.
        Ok(unsafe { core::slice::from_raw_parts(self.buf, len) })
    }
}
impl Delay for Window {
    fn delay_us(&mut self, us: u32) {
        unsafe {
            if us < 10 {
                b::__udelay(us as _);
            } else {
                b::usleep_range_state(
                    us as _,
                    us.saturating_add(us.min(1000)) as _,
                    b::TASK_UNINTERRUPTIBLE,
                );
            }
        }
    }
}
impl i2c_ap::Window for Window {
    fn read(&mut self, reg: usize) -> u16 {
        unsafe { b::readw(self.base.add(reg)) }
    }
    fn write(&mut self, reg: usize, val: u16) {
        unsafe { b::writew(val, self.base.add(reg)) }
    }
    fn read_byte(&mut self, reg: usize) -> u8 {
        unsafe { b::readb(self.base.add(reg)) }
    }
    fn write_byte(&mut self, reg: usize, val: u8) {
        unsafe { b::writeb(val, self.base.add(reg)) }
    }
    fn now_ns(&self) -> i64 {
        unsafe { b::ktime_get() }
    }
}

struct Ccu {
    window: Window,
    timing: Timing,
    clock: *mut b::clk,
    dma_clock: *mut b::clk,
}

// CcuOps callers serialize sessions. Only this entry point primes the CCU.
unsafe extern "C" fn ccu_enable(context: *mut c_void) -> i32 {
    let ccu = unsafe { &mut *context.cast::<Ccu>() };
    let rc = unsafe { clocks_on(ccu.clock, ccu.dma_clock) };
    if rc < 0 {
        return rc;
    }
    if let Err(e) = i2c_ap::ccu_enable(&mut ccu.window, ccu.timing) {
        unsafe { clocks_off(ccu.clock, ccu.dma_clock) };
        return e.to_errno();
    }
    0
}
unsafe extern "C" fn ccu_disable(context: *mut c_void) -> i32 {
    let ccu = unsafe { &mut *context.cast::<Ccu>() };
    let rc = i2c_ap::ccu_disable(&mut ccu.window);
    unsafe { clocks_off(ccu.clock, ccu.dma_clock) };
    rc.map_or_else(|e| e.to_errno(), |_| 0)
}

// AP and CCU take independent clock references. Main stays prepared from probe to remove.
unsafe fn clocks_on(main: *mut b::clk, dma: *mut b::clk) -> i32 {
    unsafe {
        let rc = clk::clk_prepare_enable(dma);
        if rc < 0 {
            return rc;
        }
        let rc = b::clk_enable(main);
        if rc < 0 {
            clk::clk_disable_unprepare(dma);
        }
        rc
    }
}
unsafe fn clocks_off(main: *mut b::clk, dma: *mut b::clk) {
    unsafe {
        b::clk_disable(main);
        clk::clk_disable_unprepare(dma);
    }
}

// The adapter lock protects the controller. Buffers may alias across
// messages; borrow TX only during staging, and copy RX after completion.
struct Transfer<'a>(&'a [i2c_msg]);
impl Messages for Transfer<'_> {
    fn count(&self) -> usize {
        self.0.len()
    }
    fn message(&self, i: usize) -> Message {
        let Some(m) = self.0.get(i) else {
            return Message {
                addr: 0,
                flags: 0,
                len: 0,
            };
        };
        Message {
            addr: m.addr,
            flags: m.flags,
            len: m.len,
        }
    }
    fn tx(&self, i: usize) -> &[u8] {
        let Some(m) = self.0.get(i) else { return &[] };
        unsafe { core::slice::from_raw_parts(m.buf, m.len as usize) }
    }
    fn receive(&mut self, i: usize, bytes: &[u8]) -> HwResult {
        let m = self.0.get(i).ok_or(HwError::Invalid)?;
        if bytes.len() != m.len as usize {
            return Err(HwError::Invalid);
        }
        unsafe { ptr::copy_nonoverlapping(bytes.as_ptr(), m.buf, bytes.len()) };
        Ok(())
    }
}
unsafe extern "C" fn transfer(adap: *mut i2c_adapter, msgs: *mut i2c_msg, count: i32) -> i32 {
    if count <= 0 || msgs.is_null() {
        return -(b::EINVAL as i32);
    }
    let ctl = unsafe { &mut *(*adap).algo_data.cast::<Controller>() };
    let mut transfer = Transfer(unsafe { core::slice::from_raw_parts(msgs, count as usize) });
    if transfer.0.iter().any(|m| m.buf.is_null()) {
        return -(b::EINVAL as i32);
    }
    let rc = unsafe { clocks_on(ctl.clock, ctl.dma.clock) };
    if rc < 0 {
        return rc;
    }
    let result = ctl.engine.execute(&mut ctl.ap, &mut ctl.dma, &mut transfer);
    unsafe { clocks_off(ctl.clock, ctl.dma.clock) };
    result.map_or_else(|e| e.to_errno(), |_| count)
}

unsafe fn map_window(
    pdev: *mut b::platform_device,
    index: u32,
    offset: u32,
    span: u32,
) -> Status<*mut c_void> {
    unsafe {
        let res = platform::platform_get_resource(pdev, b::IORESOURCE_MEM, index);
        if res.is_null()
            || (*res).end < (*res).start
            || (*res).end - (*res).start < u64::from(offset) + u64::from(span) - 1
        {
            return Err(-(b::EINVAL as i32));
        }
        let base = platform::devm_ioremap_resource(&raw mut (*pdev).dev, res);
        if b::IS_ERR(base) {
            return Err(b::PTR_ERR(base) as i32);
        }
        Ok(base.add(offset as usize))
    }
}

unsafe fn register(pdev: *mut b::platform_device) -> Status {
    unsafe {
        let dev = &raw mut (*pdev).dev;
        if (*dev).of_node.is_null() {
            return Err(-(b::ENODEV as i32));
        }
        let node = Borrowed::new((*dev).of_node);
        let nr = node
            .read_u32(c"id")
            .map(|id| id as i32)
            .unwrap_or_else(|_| b::of_alias_get_id(node.ptr(), c"i2c".as_ptr()));
        if nr < 0 {
            return Err(nr);
        }
        let offset = node.read_u32(c"ch_offset_default").unwrap_or(0x100);
        let ccu = node.read_u32(c"ch_offset_ccu").unwrap_or(0x200);
        if offset.abs_diff(ccu) < WINDOW_SIZE || (offset | ccu) % 2 != 0 {
            return Err(-(b::EINVAL as i32));
        }
        let base = map_window(
            pdev,
            0,
            0,
            offset
                .max(ccu)
                .checked_add(WINDOW_SIZE)
                .ok_or(-(b::EINVAL as i32))?,
        )?;
        let timing = Timing::for_bus(nr);
        let ap = Window {
            base: base.add(offset as usize),
        };
        // The second reg resource is already per bus. DMA channel offsets
        // are independent of the controller's 0x100 AP register stride.
        let dma_offset = node.read_u32(c"ch_offset_dma_default").unwrap_or(0);
        if dma_offset % 4 != 0 {
            return Err(-(b::EINVAL as i32));
        }
        let regs = map_window(pdev, 1, dma_offset, DMA_SIZE)?;
        let clock = clk::devm_clk_get(dev, c"main".as_ptr());
        if b::IS_ERR(clock.cast()) {
            return Err(b::PTR_ERR(clock.cast()) as i32);
        }
        // The Chopin overlays expose only main. Stock DT also gates APDMA.
        let dma_clock = clk::devm_clk_get_optional(dev, c"dma".as_ptr());
        if b::IS_ERR(dma_clock.cast()) {
            return Err(b::PTR_ERR(dma_clock.cast()) as i32);
        }
        check(b::dma_set_mask(dev, DMA_MASK))?;
        check(b::dma_set_coherent_mask(dev, DMA_MASK))?;
        let size = node.read_u32(c"apdma_size").unwrap_or(4096) as usize;
        let mut addr = 0;
        let buf = b::dmam_alloc_attrs(dev, size, &mut addr, b::GFP_KERNEL, 0).cast::<u8>();
        if buf.is_null() {
            return Err(-(b::ENOMEM as i32));
        }
        let bus =
            platform::devm_kzalloc(dev, core::mem::size_of::<Bus>(), b::GFP_KERNEL).cast::<Bus>();
        if bus.is_null() {
            return Err(-(b::ENOMEM as i32));
        }
        let ctl = &raw mut (*bus).controller;
        ctl.write(Controller {
            ap,
            clock,
            dma: Dma {
                regs,
                buf,
                addr,
                size,
                clock: dma_clock,
            },
            engine: Engine::new(timing),
        });
        let camera = &raw mut (*bus).ccu;
        camera.write(Ccu {
            timing,
            window: Window {
                base: base.add(ccu as usize),
            },
            clock,
            dma_clock,
        });
        let ops = &raw mut (*bus).ops;
        ops.write(ccu::CcuOps {
            context: camera.cast(),
            enable: ccu_enable,
            disable: ccu_disable,
        });
        let adapter = &raw mut (*bus).adapter;
        platform::dev_set_drvdata(&raw mut (*adapter).dev, ops.cast());
        (*adapter).algo = &ALGORITHM;
        (*adapter).algo_data = ctl.cast();
        (*adapter).owner = THIS_MODULE.as_ptr();
        (*adapter).dev.parent = dev;
        (*adapter).dev.of_node = node.ptr();
        (*adapter).nr = nr;
        let name = if nr == 9 {
            c"chopin-iic9-haptics"
        } else {
            c"chopin-camera-iic-ap"
        };
        let bytes = name.to_bytes_with_nul();
        ptr::copy_nonoverlapping(
            bytes.as_ptr(),
            (&raw mut (*adapter).name).cast(),
            bytes.len(),
        );
        platform::platform_set_drvdata(pdev, bus.cast());
        check(b::clk_prepare(clock))?;
        let rc = i2c::i2c_add_numbered_adapter(adapter);
        if rc < 0 {
            b::clk_unprepare(clock);
        }
        check(rc)
    }
}

unsafe extern "C" fn probe(pdev: *mut b::platform_device) -> i32 {
    unsafe { register(pdev) }.err().unwrap_or(0)
}
unsafe extern "C" fn remove(pdev: *mut b::platform_device) {
    unsafe {
        let bus = platform::platform_get_drvdata(pdev).cast::<Bus>();
        i2c::i2c_del_adapter(&raw mut (*bus).adapter);
        b::clk_unprepare((*bus).controller.clock);
    }
}

impl kernel::Module for ChopinI2cAp {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            kernel::error::to_result(DRIVER.register(
                owner.as_ptr(),
                c"chopin_i2c_ap",
                MATCHES.as_ptr(),
                probe,
                Some(remove),
            ))?;
        }
        Ok(Self)
    }
}
impl Drop for ChopinI2cAp {
    fn drop(&mut self) {
        unsafe { DRIVER.unregister() }
    }
}
