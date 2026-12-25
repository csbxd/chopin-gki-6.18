// SPDX-License-Identifier: GPL-2.0-only
//! MT6885 SCP. LK owns the boot images; the AP releases only core zero.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../core/chopin_bus/api.rs"]
mod bus;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../hw/src/scp.rs"]
pub mod scp;
use scp as wire;
use scp::{ALS, BYTES, DEBUG, FIFO_ADDR, IMAGE, LOGGER_ADDR, LOGGER_SIZE, SCP_TCM, SHARED, ULTRA};

mod api;
mod hf;
mod ipi;
#[path = "../../kmi/mod.rs"]
mod kmi;
mod platform;

use core::{
    ffi::{c_char, c_void, CStr},
    mem::size_of,
    ptr::null_mut,
};
use kernel::{bindings as b, prelude::*};
use kmi::{irq, platform as p, sync::Storage};
use platform::{
    scp_alloc, scp_boottime, scp_counter, scp_dram, scp_driver_pm, scp_free, scp_has_sensors,
    scp_infra, scp_irq, scp_panel_state, scp_publish, scp_reserved, scp_schedule, scp_status,
    scp_unpublish, scp_wakeup, scp_window,
};

module! {
    type: ChopinScp,
    name: "chopin_scp",
    authors: ["Chopin"],
    description: "MediaTek MT6885 SCP IPC and sensor hub",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-scp", "of:N*T*Cxiaomi,chopin-scpC*"],
}

type Res<T = ()> = core::result::Result<T, i32>;
const ENODEV: i32 = -(b::ENODEV as i32);
const ENOMEM: i32 = -(b::ENOMEM as i32);
const EIO: i32 = -(b::EIO as i32);
const EINVAL: i32 = -(b::EINVAL as i32);
const EBUSY: i32 = -(b::EBUSY as i32);
const EAGAIN: i32 = -(b::EAGAIN as i32);
const ETIMEDOUT: i32 = -(b::ETIMEDOUT as i32);
const EREMOTEIO: i32 = -(b::EREMOTEIO as i32);
#[allow(improper_ctypes)]
unsafe extern "C" {
    fn sysfs_emit_at(buf: *mut c_char, at: i32, fmt: *const c_char, ...) -> i32;
}

fn check(rc: i32) -> Res {
    if rc < 0 {
        Err(rc)
    } else {
        Ok(())
    }
}
fn errno(r: Res) -> i32 {
    r.err().unwrap_or(0)
}
fn checked<T>(ptr: *mut T) -> Res<*mut T> {
    if ptr.is_null() {
        Err(ENOMEM)
    } else if unsafe { b::IS_ERR(ptr.cast()) } {
        Err(ptr as i32)
    } else {
        Ok(ptr)
    }
}
fn sleep(lo: usize, hi: usize) {
    unsafe { b::usleep_range_state(lo, hi, b::TASK_UNINTERRUPTIBLE) }
}
fn deadline(ms: i64) -> i64 {
    unsafe { b::ktime_get() }.saturating_add(ms.saturating_mul(1_000_000))
}
fn expired(end: i64) -> bool {
    unsafe { b::ktime_get() >= end }
}

// Private mapped windows. All offsets are fixed register offsets or checked
// against the FIFO/packet geometry before use. devres outlives every access.
#[derive(Clone, Copy)]
struct Io(*mut c_void);
impl Io {
    fn at(self, offset: usize) -> Self {
        Self(self.0.wrapping_byte_add(offset))
    }
    fn read(self, offset: usize) -> u32 {
        unsafe { b::readl(self.at(offset).0) }
    }
    fn write(self, offset: usize, value: u32) {
        unsafe { b::writel(value, self.at(offset).0) }
    }
    fn stamp(self) -> u64 {
        self.read(4) as u64 | ((self.read(8) as u64) << 32)
    }
}

impl hw_traits::Mmio for Io {
    fn read32(&mut self, off: usize) -> hw_traits::HwResult<u32> {
        Ok(self.read(off))
    }
    fn write32(&mut self, off: usize, value: u32) -> hw_traits::HwResult {
        self.write(off, value);
        Ok(())
    }
}

#[derive(Clone, Copy)]
struct Mailbox {
    base: Io,
    tx: Io,
    rx: Io,
}
struct Noirq {
    rx: [Io; 4],
    cfg: Io,
}
struct State {
    dev: *mut b::device,
    sensors: bool,
    clk: Io,
    core0: Io,
    core1: Io,
    tcm: Io,
    cfg: Io,
    m1: Mailbox,
    m2: Mailbox,
    m3: Mailbox,
    m4: Mailbox,
    infra: *mut b::regmap,
    image: Io,
    fifo: Io,
    logger: Io,
    als: Io,
    region: [u32; 14],
    irqs: [u32; 4],
    enabled: u32,
    faults: u32,
    owned: bool,
    started: bool,
    awake: bool,
    initialized: bool,
    configured: bool,
    ready: [u32; 2],
    logger_init: bool,
    logger_sent: bool,
    reset: bool,
    wdt: bool,
    resets: u32,
    last: i32,
    seq: u32,
    reply: wire::Reply,
    response: [u8; 48],
    response_len: usize,
    stats: ipi::Stats,
    clients: [*mut hf::Client; 24],
    hf: wire::Hub,
}

impl State {
    fn ready(&self) -> bool {
        self.ready.contains(&SCP_TCM)
    }
    fn audio_ready(&self) -> bool {
        self.owned && self.started && !self.reset && self.configured && self.ready[0] == SCP_TCM
    }

    fn handoff(&self) -> bool {
        const INFO: [u32; 8] = [
            IMAGE, 0x2000, 0x9fa02000, 0x14d800, 0x9fc00000, 0x5a880, 0x9fcb5800, 0x38,
        ];
        self.clk.read(0) == 0x100
            && [4, 0x80, 0x84, 0x2c, 0x94]
                .iter()
                .all(|&i| self.clk.read(i) == 0)
            && [self.core0, self.core1]
                .iter()
                .all(|c| c.read(0) == 0xff00 && c.read(0x70) == 0)
            && self.core0.read(0x54) == 0
            && self.core0.read(0x48) == 0
            && INFO
                .iter()
                .enumerate()
                .all(|(i, &v)| self.tcm.read(4 + 4 * i) == v)
    }

    // Only entered after this driver validated and released the staged LK
    // image. Never follow firmware-provided pointers during recovery.
    fn restore(&mut self) -> Res {
        if self.wdt {
            let end = deadline(1000);
            while self.core0.read(0x70) & 2 == 0 && !expired(end) {
                sleep(19000, 20000);
            }
        }
        self.core0.write(4, 1);
        if self.wdt {
            self.core0.write(0x54, 1);
        }
        unsafe {
            b::wmb();
        }
        self.core0.read(4);
        if [0x80, 0x84, 0x2c, 0x94]
            .iter()
            .any(|&i| self.clk.read(i) != 0)
        {
            return Err(EIO);
        }
        for i in (0..SCP_TCM as usize).step_by(4) {
            self.tcm
                .write(i, if i < 0x2000 { self.image.read(i) } else { 0 });
        }
        for (i, &v) in self.region.iter().enumerate() {
            self.tcm.write(4 + 4 * i, v);
        }
        // Two 1 KiB-rounded working banks precede the pristine DRAM copy.
        const BANKS: usize = 0xb5800;
        const _: () = assert!(0x200000 + BANKS + 0x5a880 <= BYTES);
        let pool = self.image.at(0x200000);
        for i in (0..BANKS).step_by(4) {
            pool.write(i, if i < 0x5a880 { pool.read(BANKS + i) } else { 0 });
        }
        let mut pins = [0; 4];
        for ((mb, mask), status) in [self.m1, self.m2, self.m3, self.m4]
            .into_iter()
            .zip(wire::RX_OWNED)
            .zip(&mut pins)
        {
            *status = mb.rx.read(0) & mask;
            mb.rx.write(0, *status);
        }
        if wire::pending(pins) {
            wire::clear_spm(&mut self.cfg).map_err(|e| e.to_errno())?;
        }
        self.resets = self.resets.saturating_add(1);
        self.wdt = false;
        Ok(())
    }

    fn boot(&mut self) -> Res {
        if self.owned {
            self.restore()?;
        } else {
            if !self.handoff() {
                return Err(ENODEV);
            }
            for (i, v) in self.region.iter_mut().enumerate() {
                *v = self.tcm.read(4 + 4 * i);
            }
        }
        self.awake = false;
        self.ready = [0; 2];
        self.initialized = false;
        self.configured = false;
        self.logger_init = false;
        self.logger_sent = false;
        self.hf.restart();
        for (i, v) in [0x504c5402, 24, 0, 24, 32, 0x100000, 0, 0]
            .into_iter()
            .enumerate()
        {
            self.logger.write(i * 4, v);
        }
        self.als.write(0, 0xa5a5a5a5);
        unsafe {
            b::wmb();
        }
        self.core0.write(0x44, SHARED);
        self.core0.write(0x48, BYTES as u32);
        if self.core0.read(0x44) != SHARED || self.core0.read(0x48) != BYTES as u32 {
            return Err(EIO);
        }
        self.core0.write(0, 1);
        self.owned = true;
        let end = deadline(5500);
        loop {
            self.receive();
            if self.ready() {
                if !self.awake {
                    self.wake(true)?;
                }
                if self.logger_init && !self.logger_sent {
                    self.reply_logger()?;
                }
                if self.initialized {
                    break;
                }
            }
            if expired(end) {
                return Err(ETIMEDOUT);
            }
            sleep(800, 1400);
        }
        for (i, v) in [0, 0, wire::FIFO, 0].into_iter().enumerate() {
            self.fifo.write(i * 4, v);
        }
        unsafe {
            b::wmb();
        }
        self.query(0, 4, FIFO_ADDR)?;
        if !self.configured {
            return Err(-(b::ENOMSG as i32));
        }
        self.discover()?;
        self.query(0, 8, 0)?;
        if self.logger_init && !self.logger_sent {
            self.reply_logger()?;
        }
        self.hf.next_sync = deadline(3000);
        Ok(())
    }

    fn start(&mut self) -> Res {
        if self.started && !self.reset {
            return Ok(());
        }
        if self.hf.suspended {
            return Err(EAGAIN);
        }
        self.started = false;
        self.reset = false;
        let ret = self.boot();
        if self.logger_sent {
            self.stats.logger_bytes = self.logger.read(28);
            self.logger.write(8, 0);
        }
        let ret = self.release_awake(ret);
        self.last = errno(ret);
        if ret.is_err() {
            if self.owned {
                self.request_reset();
            }
            return ret;
        }
        self.started = true;
        self.hf.retries = 0;
        if self.sensors {
            for (i, &line) in self.irqs.iter().enumerate() {
                if self.enabled & (1 << i) == 0 {
                    self.enabled |= 1 << i;
                    unsafe {
                        irq::enable_irq(line);
                    }
                }
            }
            self.faults = 0;
            scp_schedule(0);
        }
        scp_status(0);
        Ok(())
    }

    fn request_reset(&mut self) {
        if !self.owned || self.reset {
            return;
        }
        self.reset = true;
        {
            scp_status(1);
            if self.sensors {
                if let Some(ms) = self.hf.retry_delay() {
                    scp_schedule(ms);
                }
            }
        }
    }
}

struct ChopinScp;
static MATCHES: p::Matches<2> = p::Matches::new([c"xiaomi,chopin-scp", c""]);
static DRIVER: Storage<b::platform_driver> = Storage::zeroed();
static ACTIVE: Storage<*mut State> = Storage::zeroed();
static LOCK: kmi::sync::Mutex = kmi::sync::Mutex::new();

// The sole mutable handle. IRQ threads and work use the same serialization
// as the two user ABIs. Unpublish before canceling work or releasing devres.
fn with_state<T>(f: impl FnOnce(&mut State) -> Res<T>) -> Res<T> {
    unsafe { LOCK.with(|| f(ACTIVE.ptr().read().as_mut().ok_or(ENODEV)?)) }
}

#[no_mangle]
unsafe extern "C" fn scp_noirq(dev: *mut b::device) -> i32 {
    // Immutable snapshot, independent of the sleeping transaction lock.
    let Some(io) = (unsafe { p::dev_get_drvdata(dev).cast::<Noirq>().as_ref() }) else {
        return 0;
    };
    let (mut cfg, mut rx) = (io.cfg, io.rx);
    errno(wire::suspend_noirq(&mut cfg, &mut rx).map_err(|e| e.to_errno()))
}

unsafe extern "C" fn irq_thread(line: i32, data: *mut c_void) -> b::irqreturn_t {
    let _ = with_state(|s| {
        if s.dev.cast::<c_void>() != data {
            return Err(ENODEV);
        }
        let i = s
            .irqs
            .iter()
            .position(|&n| n == line as u32)
            .ok_or(ENODEV)?;
        if i < 2 {
            s.receive();
            let rx = if i == 0 { s.m2.rx } else { s.m4.rx };
            if rx.read(0) & !wire::POOL_IN == 0 {
                return Ok(());
            }
        } else if (s.core0.read(0x30) | s.core1.read(0x30)) & 1 != 0 {
            let end = deadline(200);
            while s.core0.read(0x54) != 0x34 && !expired(end) {
                sleep(10, 20);
            }
            sleep(10, 20);
            for core in [s.core0, s.core1] {
                if core.read(0x30) & 1 != 0 {
                    core.write(0x30, 1);
                }
            }
            s.wdt = true;
            s.request_reset();
        } else {
            return Ok(());
        }
        // A level line with an unrecognized owner must not spin.
        if s.enabled & (1 << i) != 0 {
            unsafe { irq::disable_irq_nosync(line as u32) };
            s.enabled &= !(1 << i);
            if i < 2 {
                s.faults |= 1 << i;
            }
        }
        Ok(())
    });
    b::irqreturn_t(1)
}

unsafe fn bind(pdev: *mut b::platform_device) -> Res {
    unsafe {
        let dev = &raw mut (*pdev).dev;
        if !scp_reserved(c"mediatek,SCP-reserved".as_ptr(), IMAGE as u64, BYTES)
            || !scp_reserved(
                c"mediatek,reserve-memory-scp_share".as_ptr(),
                SHARED as u64,
                BYTES,
            )
        {
            return Err(ENODEV);
        }
        let map = |name: &CStr, addr: u64, size: usize, lk: bool| {
            checked(scp_window(pdev, name.as_ptr(), addr, size, lk)).map(Io)
        };
        let mailbox = |base, tx, rx, addr, lk| -> Res<Mailbox> {
            Ok(Mailbox {
                base: map(base, addr, 256, false)?,
                tx: map(tx, addr + 0x100, 4, lk)?,
                rx: map(rx, addr + 0x10c, 4, false)?,
            })
        };
        // All state fields are zero-valid. Keep the per-sensor tables off stack.
        let state =
            checked(p::devm_kzalloc(dev, size_of::<State>(), b::GFP_KERNEL))?.cast::<State>();
        let s = &mut *state;
        s.dev = dev;
        s.sensors = scp_has_sensors(dev);
        s.infra = checked(scp_infra(dev))?;
        s.tcm = map(c"scp_sram_base", 0x10500000, SCP_TCM as usize, false)?;
        s.clk = map(c"scp_clkreg", 0x10721000, 4096, false)?;
        s.cfg = map(c"scp_cfgreg", 0x10724000, 4096, false)?;
        s.core0 = map(c"scp_cfgreg_core0", 0x10730000, 4096, false)?;
        s.core1 = map(c"scp_cfgreg_core1", 0x10740000, 4096, false)?;
        s.m1 = mailbox(c"mbox1_base", c"mbox1_set", c"mbox1_clr", 0x107fc000, true)?;
        s.m2 = mailbox(c"mbox2_base", c"mbox2_set", c"mbox2_clr", 0x107fd000, false)?;
        s.m3 = mailbox(c"mbox3_base", c"mbox3_set", c"mbox3_clr", 0x107fe000, false)?;
        s.m4 = mailbox(c"mbox4_base", c"mbox4_set", c"mbox4_clr", 0x107ff000, true)?;
        s.image = Io(checked(scp_dram(dev, IMAGE as u64, BYTES))?);
        s.fifo = Io(checked(scp_dram(dev, FIFO_ADDR as u64, 0x100000))?);
        s.logger = Io(checked(scp_dram(
            dev,
            LOGGER_ADDR as u64,
            LOGGER_SIZE as usize,
        ))?);
        s.als = Io(checked(scp_dram(dev, ALS as u64, 0x400))?);
        let io = checked(p::devm_kzalloc(dev, size_of::<Noirq>(), b::GFP_KERNEL))?.cast::<Noirq>();
        io.write(Noirq {
            rx: [s.m1.rx, s.m2.rx, s.m3.rx, s.m4.rx],
            cfg: s.cfg,
        });
        p::platform_set_drvdata(pdev, io.cast());
        let sensors = s.sensors;
        if sensors {
            for (i, name) in [c"mbox2", c"mbox4", c"ipc0", c"ipc1"]
                .into_iter()
                .enumerate()
            {
                let n = scp_irq(pdev, name.as_ptr(), i >= 2);
                check(n)?;
                s.irqs[i] = n as u32;
                check(irq::devm_request_threaded_irq(
                    dev,
                    n as u32,
                    None,
                    Some(irq_thread),
                    (b::IRQF_NO_AUTOEN | b::IRQF_ONESHOT | b::IRQF_TRIGGER_HIGH) as usize,
                    c"chopin-scp".as_ptr(),
                    dev.cast(),
                ))?;
            }
        }
        scp_publish(dev, sensors)?;
        LOCK.with(|| ACTIVE.ptr().write(state));
        if sensors {
            if let Err(e) = check(hf::MISC.register(dev)) {
                platform::stop_notifiers();
                LOCK.with(|| ACTIVE.ptr().write(null_mut()));
                scp_unpublish(dev);
                return Err(e);
            }
        }
        Ok(())
    }
}

unsafe extern "C" fn probe(pdev: *mut b::platform_device) -> i32 {
    errno(unsafe { bind(pdev) })
}
unsafe extern "C" fn remove(pdev: *mut b::platform_device) {
    unsafe {
        let dev = &raw mut (*pdev).dev;
        platform::stop_notifiers();
        let sensors = LOCK.with(|| {
            let s = &mut *ACTIVE.ptr().replace(null_mut());
            s.detach();
            for (i, &line) in s.irqs.iter().enumerate() {
                if s.enabled & (1 << i) != 0 {
                    irq::disable_irq_nosync(line);
                }
            }
            s.sensors
        });
        if sensors {
            hf::MISC.unregister();
        }
        scp_unpublish(dev);
        p::platform_set_drvdata(pdev, null_mut());
    }
}

impl kernel::Module for ChopinScp {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LOCK.init(c"chopin_scp");
            hf::init_ops(owner.as_ptr());
            platform::init_audio(owner.as_ptr());
            let driver = DRIVER.ptr();
            (*driver).probe = Some(probe);
            (*driver).remove = Some(remove);
            (*driver).driver.name = c"chopin-scp".as_ptr();
            (*driver).driver.of_match_table = MATCHES.as_ptr();
            scp_driver_pm(driver);
            kernel::error::to_result(p::__platform_driver_register(driver, owner.as_ptr()))?;
        }
        Ok(Self)
    }
}
impl Drop for ChopinScp {
    fn drop(&mut self) {
        unsafe { p::platform_driver_unregister(DRIVER.ptr()) }
    }
}
