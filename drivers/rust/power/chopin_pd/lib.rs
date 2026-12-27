// SPDX-License-Identifier: GPL-2.0-only
//! Chopin MT6360 Type-C and Power Delivery policy engine.
#![deny(unsafe_op_in_unsafe_fn)]
mod api;
mod class;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
#[path = "../../hw/src/pd.rs"]
#[doc(hidden)]
pub mod pd;

use api::{chopin_tcpm_pd_info as Info, SetVbus};
use class::{Classes, View};
use core::{
    ffi::c_void,
    ptr,
    sync::atomic::{AtomicU32, Ordering},
};
use hw_traits::{Delay, HwError, HwResult, I2cBus};
use kernel::{bindings as b, prelude::*};
use kmi::{
    i2c::{i2c_adapter, i2c_client},
    irq, of,
    sync::{Mutex, Storage},
    work,
};
use pd::*;

module! {
    type: ChopinPd,
    name: "chopin_pd",
    authors: ["Chopin"],
    description: "MT6360 Type-C, USB PD 3.0, PPS and Xiaomi adapter transactions",
    license: "GPL",
}

const STALE: i32 = -(b::ESTALE as i32);

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn i2c_new_dummy_device(adap: *mut i2c_adapter, address: u16) -> *mut i2c_client;
    fn i2c_unregister_device(client: *mut i2c_client);
    fn devm_free_irq(dev: *mut b::device, irq: u32, data: *mut c_void);
    fn ktime_get_boot_fast_ns() -> u64;
    fn __msecs_to_jiffies(ms: u32) -> usize;
    fn wakeup_source_register(dev: *mut b::device, name: *const core::ffi::c_char) -> *mut c_void;
    fn wakeup_source_unregister(ws: *mut c_void);
    fn pm_wakeup_ws_event(ws: *mut c_void, ms: u32, hard: bool);
}
fn check(rc: i32) -> Io {
    if rc < 0 {
        Err(rc)
    } else {
        Ok(())
    }
}
fn checked<T>(p: *mut T) -> Io<*mut T> {
    if p.is_null() {
        Err(NODEV)
    } else if p as usize >= (-(b::MAX_ERRNO as isize)) as usize {
        Err(p as i32)
    } else {
        Ok(p)
    }
}
fn now() -> u64 {
    unsafe { ktime_get_boot_fast_ns() / 1_000_000 }
}
fn sleep_us(lo: usize, hi: usize) {
    unsafe {
        b::usleep_range_state(lo, hi, b::TASK_UNINTERRUPTIBLE);
    }
}

// LIFE serializes binding. CALL admits one blocking transaction; teardown
// invalidates its epoch without waiting for CALL. PORT owns all policy and
// hardware operations. PMU readers use only the separate class snapshot.
static LIFE: Mutex = Mutex::new();
static CALL: Mutex = Mutex::new();
static LOCK: Mutex = Mutex::new();
static PORT: Storage<Option<Controller>> = Storage::zeroed();
static WORK: Storage<work::FreezableWork> = Storage::zeroed();
static EPOCH: AtomicU32 = AtomicU32::new(0);

fn locked<T>(f: impl FnOnce(&mut Controller) -> Io<T>) -> Io<T> {
    unsafe { LOCK.with(|| (*PORT.ptr()).as_mut().ok_or(NODEV).and_then(f)) }
}
fn bump() {
    EPOCH.fetch_add(1, Ordering::AcqRel);
}

type Controller = Port<Bus, Linux>;
struct Bus {
    client: *mut i2c_client,
}
impl Delay for Bus {
    fn delay_us(&mut self, us: u32) {
        sleep_us(us as usize, us as usize + 100)
    }
}
impl I2cBus for Bus {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        use kmi::i2c::*;
        if addr != ADDRESS {
            return Err(HwError::NoDev);
        }
        // SAFETY: the dummy client lives through the final work/IRQ drain.
        let rc = unsafe {
            match (tx, rx.len()) {
                ([reg], 1 | 2) => {
                    let v = if rx.len() == 1 {
                        i2c_smbus_read_byte_data(self.client, *reg)
                    } else {
                        i2c_smbus_read_word_data(self.client, *reg)
                    };
                    if v >= 0 {
                        rx.copy_from_slice(&v.to_le_bytes()[..rx.len()]);
                    }
                    v
                }
                ([reg], n @ 3..=32) => {
                    let count =
                        i2c_smbus_read_i2c_block_data(self.client, *reg, n as u8, rx.as_mut_ptr());
                    if count >= 0 && count as usize != n {
                        return Err(HwError::Io);
                    }
                    count
                }
                ([reg, v], 0) => i2c_smbus_write_byte_data(self.client, *reg, *v),
                ([reg, l, h], 0) => {
                    i2c_smbus_write_word_data(self.client, *reg, u16::from_le_bytes([*l, *h]))
                }
                ([reg, data @ ..], 0) if (3..=32).contains(&data.len()) => {
                    i2c_smbus_write_i2c_block_data(
                        self.client,
                        *reg,
                        data.len() as u8,
                        data.as_ptr(),
                    )
                }
                _ => return Err(HwError::Invalid),
            }
        };
        check(rc).map_err(HwError::Errno)
    }
}
struct Linux {
    dev: *mut b::device,
    irq: u32,
    wake: *mut c_void,
    wake_irq: bool,
    classes: Classes,
    set_vbus: SetVbus,
}
impl Platform for Linux {
    fn now(&self) -> u64 {
        now()
    }
    fn bump(&self) {
        bump()
    }
    fn irq_enabled(&self, on: bool) {
        unsafe {
            if on {
                irq::enable_irq(self.irq)
            } else {
                irq::disable_irq_nosync(self.irq)
            }
        }
    }
    fn schedule(&self, ms: u32) {
        unsafe { work::FreezableWork::schedule(WORK.ptr(), __msecs_to_jiffies(ms)) }
    }
    fn power(&self, source: bool, sink: bool) -> Io {
        check(unsafe { (self.set_vbus)(source, sink) })
    }
    fn wake_for(&self, ms: u32) {
        unsafe { pm_wakeup_ws_event(self.wake, ms, false) };
    }
    fn publish(&mut self, cc: Cc, vbus: bool, pd: &Pd) -> Io {
        let (vid, pid) = if pd.identity.0 != 0 {
            pd.identity
        } else {
            pd.extended
        };
        self.classes.publish(View {
            valid: true,
            cc,
            contract: pd.active,
            host: pd.host,
            pps: pd.supports_pps(),
            vbus,
            rev: pd.revision,
            info: Info {
                attached: cc.role != Role::Open,
                pd_ready: pd.ready(),
                is_sink: cc.role == Role::Sink,
                uvdm_connected: pd.connected && pd.active.position != 0 && !pd.source,
                nr_source_caps: pd.caps.count,
                source_caps: pd.caps.words,
                partner_vid: vid,
                partner_pid: pid,
                session_seq: chopin_tcpm_session(),
            },
        })
    }
}
fn run(irq: bool) {
    let _ = locked(|p| {
        if irq {
            p.platform.wake_for(500);
        }
        if let Err(e) = p.poll() {
            if !p.dirty {
                pr_warn!("TCPC error {}, resetting port\n", e);
            }
            p.fail();
        }
        p.schedule();
        Ok(())
    });
}
unsafe extern "C" fn interrupt(_: i32, _: *mut c_void) -> b::irqreturn {
    run(true);
    b::irqreturn::IRQ_HANDLED
}
unsafe extern "C" fn timer(_: *mut b::work_struct) {
    run(false);
}

unsafe fn board(node: *mut b::device_node) -> Io<Board> {
    unsafe {
        let mut sink = Objects::default();
        let n = b::of_property_read_variable_u32_array(
            node,
            c"sink-pdos".as_ptr(),
            sink.words.as_mut_ptr(),
            1,
            7,
        );
        check(n)?;
        sink.count = n as u8;
        let (mut source, mut mw, mut ma) = (0, 0, 0);
        check(of::of_property_read_u32(
            node,
            c"source-pdos".as_ptr(),
            &mut source,
        ))?;
        check(of::of_property_read_u32(
            node,
            c"op-sink-microwatt".as_ptr(),
            &mut mw,
        ))?;
        let _ =
            of::of_property_read_u32(node, c"xiaomi,verified-pps-max-microamp".as_ptr(), &mut ma);
        let caps = Board {
            sink,
            source,
            floor_mw: mw / 1000,
            verified_ma: ma / 1000,
        };
        if !caps.valid() {
            return Err(INVALID);
        }
        Ok(caps)
    }
}

unsafe fn bind(client: *mut i2c_client, callback: SetVbus) -> Io {
    unsafe {
        if LOCK.with(|| (*PORT.ptr()).is_some()) {
            return Err(BUSY);
        }
        let dev = &raw mut (*client).dev;
        if (*client).addr != PMU_ADDRESS || (*client).irq <= 0 || (*dev).of_node.is_null() {
            return Err(INVALID);
        }
        let irq = (*client).irq as u32;
        let connector = checked(b::of_get_child_by_name(
            (*dev).of_node,
            c"connector".as_ptr(),
        ))?;
        let board = board(connector)?;
        let classes = Classes::register(dev, connector)?;
        let dummy = checked(i2c_new_dummy_device((*client).adapter, ADDRESS))?;
        let mut tcpc = Tcpc(Bus { client: dummy });
        if let Err(e) = tcpc.identify() {
            i2c_unregister_device(dummy);
            return Err(e);
        }
        let ws = wakeup_source_register(dev, c"chopin_pd".as_ptr());
        if ws.is_null() {
            i2c_unregister_device(dummy);
            return Err(-(b::ENOMEM as i32));
        }
        let data = WORK.ptr().cast();
        let rc = tcpc.init().and_then(|_| {
            check(irq::devm_request_threaded_irq(
                dev,
                irq,
                None,
                Some(interrupt),
                b::IRQF_ONESHOT as usize,
                c"chopin-pd".as_ptr(),
                data,
            ))
        });
        if let Err(e) = rc {
            tcpc.stop(false);
            wakeup_source_unregister(ws);
            i2c_unregister_device(dummy);
            return Err(e);
        }
        let mut port = Port::new(
            tcpc,
            Linux {
                dev,
                irq,
                wake: ws,
                wake_irq: irq::enable_irq_wake(irq) == 0,
                classes,
                set_vbus: callback,
            },
            board,
        );
        bump();
        let result = LOCK.with(|| {
            let result = port.tcpc.enable().and_then(|_| port.publish());
            PORT.ptr().write(Some(port));
            result
        });
        if result.is_err() {
            unbind(false);
        } else {
            run(false);
        }
        result
    }
}

fn unbind(shutdown: bool) {
    unsafe {
        let Some(mut p) = LOCK.with(|| (*PORT.ptr()).take()) else {
            return;
        };
        bump();
        class::invalidate();
        if p.platform.wake_irq {
            irq::disable_irq_wake(p.platform.irq);
        }
        if p.dirty {
            irq::enable_irq(p.platform.irq);
        }
        devm_free_irq(p.platform.dev, p.platform.irq, WORK.ptr().cast());
        work::FreezableWork::drain(WORK.ptr());
        let off = p.platform.power(false, false);
        p.tcpc.stop(shutdown && off.is_ok());
        wakeup_source_unregister(p.platform.wake);
        i2c_unregister_device(p.tcpc.0.client);
        drop(p);
    }
}

/// Bind the TCPC on the PMU's adapter, using the PMU connector and IRQ.
/// # Safety
/// PMU must retain both arguments until synchronous unregister or shutdown.
#[no_mangle]
pub(crate) unsafe extern "C" fn chopin_pd_register(
    pmu: *mut i2c_client,
    callback: Option<SetVbus>,
) -> i32 {
    let Some(cb) = callback else { return INVALID };
    if pmu.is_null() {
        return INVALID;
    }
    unsafe { LIFE.with(|| bind(pmu, cb)).map_or_else(|e| e, |_| 0) }
}
/// Drain the IRQ, policy worker and all PMU callbacks before unbinding.
#[no_mangle]
pub(crate) extern "C" fn chopin_pd_unregister() {
    unsafe { LIFE.with(|| unbind(false)) }
}
/// Unbind and run the K10A CC detach and autonomous I2C reset sequence.
#[no_mangle]
pub(crate) extern "C" fn chopin_pd_shutdown() {
    unsafe { LIFE.with(|| unbind(true)) }
}

/// Read the connection generation without acquiring the PMU or port locks.
#[no_mangle]
pub(crate) extern "C" fn chopin_tcpm_session() -> u32 {
    EPOCH.load(Ordering::Acquire)
}

/// # Safety
/// `out` must point to writable Info storage.
#[no_mangle]
pub(crate) unsafe extern "C" fn chopin_tcpm_get_info(out: *mut Info) -> i32 {
    if out.is_null() {
        return INVALID;
    }
    let v = class::view();
    unsafe {
        out.write(v.info);
    }
    if v.valid && v.info.session_seq == chopin_tcpm_session() {
        0
    } else {
        NODEV
    }
}

fn transact(command: Command, seq: u32) -> Io<Reply> {
    // Never hold the hardware mutex while waiting for a response. Replies
    // are copied under that mutex and never retain a caller-owned buffer.
    unsafe { CALL.with(|| pd::exchange(command, &mut Session(seq))) }
}
struct Session(u32);
impl Session {
    fn access<T>(&self, f: impl FnOnce(&mut Controller) -> Io<T>) -> Io<T> {
        locked(|p| {
            if self.0 == chopin_tcpm_session() {
                f(p)
            } else {
                Err(STALE)
            }
        })
    }
}
impl pd::Transaction for Session {
    fn now(&self) -> u64 {
        now()
    }
    fn sleep(&mut self, lo: usize, hi: usize) {
        sleep_us(lo, hi)
    }
    fn begin(&mut self, cmd: Command) -> Io {
        self.access(|p| p.begin(cmd))
    }
    fn completion(&mut self, cmd: Command, end: u64) -> Io<Option<Reply>> {
        self.access(|p| p.completion(cmd, end))
    }
}

/// # Safety
/// Each non-null pointer must be writable.
#[no_mangle]
pub(crate) unsafe extern "C" fn chopin_tcpm_get_source_cap_ext(
    vid: *mut u16,
    pid: *mut u16,
) -> i32 {
    match transact(Command::Extended, chopin_tcpm_session()) {
        Err(e) => e,
        Ok(reply) => {
            unsafe {
                if !vid.is_null() {
                    vid.write(reply.extended.0);
                }
                if !pid.is_null() {
                    pid.write(reply.extended.1);
                }
            }
            0
        }
    }
}

/// # Safety
/// Caller supplies `cnt` readable words and, for a reply, `*capacity`
/// writable words. Capacity is updated only after a matched SOP response.
#[no_mangle]
pub(crate) unsafe extern "C" fn chopin_tcpm_send_uvdm(
    header: u32,
    data: *const u32,
    cnt: i32,
    resp: *mut u32,
    capacity: *mut i32,
    seq: u32,
) -> i32 {
    if !(0..7).contains(&cnt) || (cnt != 0 && data.is_null()) {
        return INVALID;
    }
    let n = if resp.is_null() || capacity.is_null() {
        0
    } else {
        unsafe { *capacity }
    };
    if n < 0 {
        return INVALID;
    }
    let input = if cnt == 0 {
        &[]
    } else {
        unsafe { core::slice::from_raw_parts(data, cnt as usize) }
    };
    let Ok(objects) = Objects::uvdm(header, input) else {
        return INVALID;
    };
    match transact(Command::Vendor(objects), seq) {
        Err(e) => e,
        Ok(reply) => {
            if !resp.is_null() && !capacity.is_null() {
                let count = n.min(i32::from(reply.objects.count));
                unsafe {
                    ptr::copy_nonoverlapping(reply.objects.words.as_ptr(), resp, count as usize);
                    *capacity = count;
                }
            }
            0
        }
    }
}
/// Withdraw the authenticated adapter current rating for this connection.
#[no_mangle]
pub(crate) extern "C" fn chopin_tcpm_revoke_pps(seq: u32) {
    let _ = locked(|p| {
        if seq == chopin_tcpm_session() {
            p.revoke();
        }
        Ok(())
    });
}
/// Refresh source PDOs and await a new fixed contract after verification.
#[no_mangle]
pub(crate) extern "C" fn chopin_tcpm_request_source_caps(seq: u32, mi_adapter: bool) -> i32 {
    let rc = transact(Command::Refresh(mi_adapter), seq).map_or_else(|e| e, |_| 0);
    kmi::profile::lab_info!("67W source_caps seq={} mi={} rc={}\n", seq, mi_adapter, rc);
    rc
}

// Coerce each declaration and its implementation to the same function
// pointer type so signature drift is caught when compiling the provider.
macro_rules! check_abi {
    ($name:ident($($arg:ty),*) $(-> $ret:ty)?) => {
        const _: [unsafe extern "C" fn($($arg),*) $(-> $ret)?; 2] = [api::$name, $name];
    };
}
check_abi!(chopin_pd_register(*mut i2c_client, Option<SetVbus>) -> i32);
check_abi!(chopin_pd_unregister());
check_abi!(chopin_pd_shutdown());
check_abi!(chopin_tcpm_session() -> u32);
check_abi!(chopin_tcpm_get_info(*mut Info) -> i32);
check_abi!(chopin_tcpm_get_source_cap_ext(*mut u16, *mut u16) -> i32);
check_abi!(chopin_tcpm_send_uvdm(u32, *const u32, i32, *mut u32, *mut i32, u32) -> i32);
check_abi!(chopin_tcpm_revoke_pps(u32));
check_abi!(chopin_tcpm_request_source_caps(u32, bool) -> i32);

struct ChopinPd;
impl kernel::Module for ChopinPd {
    fn init(_: &'static ThisModule) -> Result<Self> {
        unsafe {
            LIFE.init(c"pd_lifetime");
            LOCK.init(c"pd_hardware");
            CALL.init(c"pd_transaction");
            class::init();
            PORT.ptr().write(None);
            work::FreezableWork::init(WORK.ptr(), timer);
        }
        Ok(Self)
    }
}
impl Drop for ChopinPd {
    fn drop(&mut self) {
        chopin_pd_unregister();
    }
}
