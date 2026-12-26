// SPDX-License-Identifier: GPL-2.0-only
//! Rust implementation of the SCP platform glue.
use super::{
    bus,
    ipi::{scp_measure, scp_show},
    kmi::{
        misc::Misc, of::of_parse_phandle, profile, sync::Storage, wait::WaitQueue,
        work::FreezableWork,
    },
    scp_noirq, wire,
};
use core::{
    ffi::{c_char, c_void},
    mem::{offset_of, size_of},
    ptr,
    sync::atomic::{AtomicBool, AtomicI32, Ordering},
};
use kernel::bindings as b;

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn of_find_compatible_node(
        from: *mut b::device_node,
        ty: *const c_char,
        compatible: *const c_char,
    ) -> *mut b::device_node;
    fn of_address_to_resource(np: *mut b::device_node, index: i32, r: *mut b::resource) -> i32;
    fn of_reserved_mem_lookup(np: *mut b::device_node) -> *const reserved_mem;
    fn of_property_match_string(
        np: *mut b::device_node,
        prop: *const c_char,
        string: *const c_char,
    ) -> i32;
    fn of_irq_get_byname(np: *mut b::device_node, name: *const c_char) -> i32;
    fn platform_get_resource_byname(
        pdev: *mut b::platform_device,
        ty: u32,
        name: *const c_char,
    ) -> *mut b::resource;
    fn syscon_regmap_lookup_by_phandle(
        np: *mut b::device_node,
        name: *const c_char,
    ) -> *mut b::regmap;
    fn devm_ioremap_resource(dev: *mut b::device, r: *mut b::resource) -> *mut c_void;
    fn devm_ioremap_wc(dev: *mut b::device, base: u64, size: usize) -> *mut c_void;
    fn pm_wakeup_dev_event(dev: *mut b::device, ms: u32, hard: bool);
    fn ktime_get_boot_fast_ns() -> u64;
    fn __kvmalloc_node_noprof(
        size: usize,
        buckets: *mut c_void,
        align: usize,
        flags: u32,
        node: i32,
    ) -> *mut c_void;
    fn kvfree_sensitive(ptr: *mut c_void, size: usize);
    fn devm_device_add_group(dev: *mut b::device, group: *const b::attribute_group) -> i32;
    fn device_set_wakeup_capable(dev: *mut b::device, capable: bool);
    fn device_set_wakeup_enable(dev: *mut b::device, enabled: bool) -> i32;
    fn register_pm_notifier(nb: *mut b::notifier_block) -> i32;
    fn unregister_pm_notifier(nb: *mut b::notifier_block) -> i32;
    fn __msecs_to_jiffies(ms: u32) -> u64;

}

#[repr(C)]
struct reserved_mem {
    name: *const c_char,
    fdt_node: usize,
    ops: *const c_void,
    base: u64,
    size: u64,
    priv_: *mut c_void,
}

const _: () = assert!(
    size_of::<reserved_mem>() == 48
        && offset_of!(reserved_mem, base) == 24
        && offset_of!(reserved_mem, size) == 32
);
pub(crate) unsafe fn scp_reserved(name: *const c_char, base: u64, size: usize) -> bool {
    let np = unsafe { of_find_compatible_node(ptr::null_mut(), ptr::null(), name) };
    if np.is_null() {
        return false;
    }
    if !unsafe { b::of_property_read_bool(np, c"no-map".as_ptr()) } {
        return false;
    }
    let rmem = unsafe { of_reserved_mem_lookup(np) };
    if !rmem.is_null() {
        let matched = unsafe { (*rmem).base == base && (*rmem).size as usize == size };
        return matched;
    }
    // Only the fixed LK image can fall back to reg. The dynamically allocated
    // scp_share node has no reg property and must resolve via reserved_mem.
    if base != wire::IMAGE as u64 {
        return false;
    }
    let mut r = unsafe { core::mem::zeroed::<b::resource>() };
    let matched = unsafe {
        of_address_to_resource(np, 0, &mut r) == 0
            && r.start == base
            && (r.end.wrapping_sub(r.start).wrapping_add(1)) as usize == size
    };
    matched
}
pub(crate) unsafe fn scp_window(
    pdev: *mut b::platform_device,
    name: *const c_char,
    base: u64,
    size: usize,
    lk_only: bool,
) -> *mut c_void {
    let dev = unsafe { &raw mut (*pdev).dev };
    let np = unsafe { of_parse_phandle((*dev).of_node, c"xiaomi,lk-scp".as_ptr(), 0) };
    if np.is_null() {
        return unsafe { b::ERR_PTR(-(b::ENODEV as isize)) };
    }
    let i = unsafe { of_property_match_string(np, c"reg-names".as_ptr(), name) };
    let mut lk = unsafe { core::mem::zeroed::<b::resource>() };
    if i < 0
        || unsafe { of_address_to_resource(np, i, &mut lk) } != 0
        || lk.start != base
        || lk.end.checked_sub(lk.start) != (size as u64).checked_sub(1)
    {
        return unsafe { b::ERR_PTR(-(b::EINVAL as isize)) };
    }
    let res = if lk_only {
        &mut lk
    } else {
        unsafe { platform_get_resource_byname(pdev, b::IORESOURCE_MEM, name) }
    };
    if res.is_null()
        || unsafe {
            (*res).start != base
                || (*res).end.checked_sub((*res).start) != (size as u64).checked_sub(1)
        }
    {
        return unsafe { b::ERR_PTR(-(b::EINVAL as isize)) };
    }
    unsafe { devm_ioremap_resource(dev, res) }
}
pub(crate) unsafe fn scp_irq(pdev: *mut b::platform_device, name: *const c_char, lk: bool) -> i32 {
    let np = unsafe { of_parse_phandle((*pdev).dev.of_node, c"xiaomi,lk-scp".as_ptr(), 0) };
    let irq = if np.is_null() {
        -(b::ENODEV as i32)
    } else {
        unsafe { of_irq_get_byname(np, name) }
    };
    if irq <= 0 || lk {
        return if irq == 0 { -(b::EINVAL as i32) } else { irq };
    }
    let overlay = unsafe { b::platform_get_irq_byname(pdev, name) };
    if overlay < 0 || overlay == irq {
        overlay
    } else {
        -(b::EINVAL as i32)
    }
}
pub(crate) unsafe fn scp_infra(dev: *mut b::device) -> *mut b::regmap {
    unsafe { syscon_regmap_lookup_by_phandle((*dev).of_node, c"xiaomi,infra".as_ptr()) }
}
pub(crate) unsafe fn scp_has_sensors(dev: *mut b::device) -> bool {
    unsafe { b::of_property_read_bool((*dev).of_node, c"xiaomi,android-sensors".as_ptr()) }
}
pub(crate) unsafe fn scp_dram(dev: *mut b::device, base: u64, size: usize) -> *mut c_void {
    unsafe { devm_ioremap_wc(dev, base, size) }
}
pub(crate) unsafe fn scp_counter() -> u64 {
    let n: u64;
    unsafe {
        core::arch::asm!("isb; mrs {}, cntvct_el0", out(reg) n, options(nomem, nostack));
    }
    n
}
pub(crate) unsafe fn scp_boottime() -> u64 {
    unsafe { ktime_get_boot_fast_ns() }
}
pub(crate) fn scp_wakeup(dev: *mut b::device, ms: u32) {
    unsafe { pm_wakeup_dev_event(dev, ms, false) }
}
pub(crate) unsafe fn scp_alloc(size: usize) -> *mut c_void {
    unsafe {
        __kvmalloc_node_noprof(
            size,
            ptr::null_mut(),
            8,
            b::GFP_KERNEL | b::__GFP_ZERO,
            b::NUMA_NO_NODE,
        )
    }
}
pub(crate) unsafe fn scp_free(p: *mut c_void, size: usize) {
    unsafe { kvfree_sensitive(p, size) }
}

pub(super) fn scp_resource(fid: u32, request: u32) -> i32 {
    let mut result = b::arm_smccc_res::default();
    // SAFETY: synchronous SMCCC call, scalar inputs and a stack result.
    unsafe {
        b::__arm_smccc_smc(
            fid as _,
            request as _,
            0,
            0,
            0,
            0,
            0,
            0,
            &mut result,
            ptr::null_mut(),
        );
    }
    result.a0 as i32
}

static RECONCILE: Storage<FreezableWork> = Storage::zeroed();
pub(super) fn queue_recovery() {
    // Caller holds LOCK on a published device. Preserve any pending backoff.
    unsafe { FreezableWork::queue(RECONCILE.ptr(), __msecs_to_jiffies(1000) as usize) };
}
pub(crate) fn scp_schedule(ms: u32) {
    // Sources are drained before the final synchronous cancellation.
    unsafe { FreezableWork::schedule(RECONCILE.ptr(), __msecs_to_jiffies(ms) as usize) }
}

static AUDIO: Misc = Misc::new();
static QUEUE: WaitQueue = WaitQueue::new();
static LAST: AtomicI32 = AtomicI32::new(super::ENODEV);
static PENDING: AtomicI32 = AtomicI32::new(-1);
static PANEL: AtomicBool = AtomicBool::new(false);
pub(crate) fn scp_panel_state() -> bool {
    PANEL.load(Ordering::Acquire)
}

// Vendor drm/mi_disp_notifier.h, not a kernel binding. Event 1 borrows
// the primary display's int DPMS mode only for the blocking call chain.
#[repr(C)]
struct DisplayEvent {
    disp_id: i32,
    data: *const i32,
}
const _: () = assert!(size_of::<DisplayEvent>() == 16 && offset_of!(DisplayEvent, data) == 8);
static DISPLAY_NB: Storage<b::notifier_block> = Storage::zeroed();

unsafe extern "C" fn display(_: *mut b::notifier_block, event: usize, data: *mut c_void) -> i32 {
    if event != 1 || data.is_null() {
        return 0;
    }
    let payload = unsafe { &*data.cast::<DisplayEvent>() };
    let Some(&mode) = (unsafe { payload.data.as_ref() }) else {
        return 0;
    };
    let Some(off) = wire::panel_off(payload.disp_id, mode) else {
        return 0;
    };
    if PANEL.swap(off, Ordering::AcqRel) != off {
        scp_schedule(0);
    }
    1
}

pub(super) unsafe fn init_audio(owner: *mut b::module) {
    unsafe { AUDIO.init(owner, c"audio_scp", audio_ioctl) }
}

unsafe extern "C" fn audio_ioctl(_: *mut b::file, cmd: u32, arg: usize) -> isize {
    match cmd {
        0x80047300 => {
            let ready = (LAST.load(Ordering::Acquire) == 0) as u32;
            if unsafe { b::copy_to_user(arg as *mut c_void, (&ready as *const u32).cast(), 4) } != 0
            {
                -(b::EFAULT as isize)
            } else {
                0
            }
        }
        0x80047301 => match QUEUE.wait(None, || {
            let event = PENDING.swap(-1, Ordering::AcqRel);
            if event != -1 {
                Some(event)
            } else if LAST.load(Ordering::Acquire) == super::ENODEV {
                Some(super::ENODEV)
            } else {
                None
            }
        }) {
            Ok(Some(event)) => event as isize,
            _ => -(b::EINTR as isize),
        },
        _ => -(b::ENOTTY as isize),
    }
}
#[no_mangle]
pub(crate) extern "C" fn scp_status(event: i32) {
    LAST.store(event, Ordering::Release);
    PENDING.store(event, Ordering::Release);
    QUEUE.wake_all();
}
static ATTRS: Storage<[b::device_attribute; 4]> = Storage::zeroed();
static ATTR_PTRS: Storage<[*mut b::attribute; 5]> = Storage::zeroed();
static GROUP: Storage<b::attribute_group> = Storage::zeroed();
unsafe extern "C" fn result_show(
    _: *mut b::device,
    _: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    unsafe { scp_show(buf, 0) }
}
unsafe extern "C" fn streaming_show(
    _: *mut b::device,
    _: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    unsafe { scp_show(buf, 1) }
}
unsafe extern "C" fn handoff_show(
    _: *mut b::device,
    _: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    unsafe { scp_show(buf, 2) }
}
unsafe extern "C" fn measure_store(
    _: *mut b::device,
    _: *mut b::device_attribute,
    buf: *const c_char,
    len: usize,
) -> isize {
    let input = unsafe { core::slice::from_raw_parts(buf.cast::<u8>(), len) };
    if input != b"accelerometer\n" && input != b"accelerometer" {
        return -(b::EINVAL as isize);
    }
    let rc = scp_measure();
    if rc != 0 {
        rc as isize
    } else {
        len as isize
    }
}
unsafe fn init_group(
    group: *mut b::attribute_group,
    names: &[&'static core::ffi::CStr],
    shows: &[unsafe extern "C" fn(
        *mut b::device,
        *mut b::device_attribute,
        *mut c_char,
    ) -> isize],
    store: Option<
        unsafe extern "C" fn(
            *mut b::device,
            *mut b::device_attribute,
            *const c_char,
            usize,
        ) -> isize,
    >,
) {
    unsafe {
        let attrs = ATTRS.ptr().cast::<b::device_attribute>();
        let ptrs = ATTR_PTRS.ptr().cast::<*mut b::attribute>();
        for (i, name) in names.iter().enumerate() {
            (*attrs.add(i)).attr.name = name.as_ptr();
            let is_store = store.is_some() && i == names.len() - 1;
            (*attrs.add(i)).attr.mode = if is_store { 0o200 } else { 0o400 };
            (*attrs.add(i)).show = if is_store {
                None
            } else {
                shows.get(i).copied()
            };
            (*attrs.add(i)).store = if is_store { store } else { None };
            *ptrs.add(i) = &raw mut (*attrs.add(i)).attr;
        }
        *ptrs.add(names.len()) = ptr::null_mut();
        (*group).attrs = ptrs;
    }
}
static PM_NB: Storage<b::notifier_block> = Storage::zeroed();
static PM: Storage<b::dev_pm_ops> = Storage::zeroed();
pub(crate) unsafe fn scp_driver_pm(driver: *mut b::platform_driver) {
    unsafe {
        (*PM.ptr()).suspend_noirq = Some(scp_noirq);
        (*driver).driver.pm = PM.ptr();
        (*driver).driver.suppress_bind_attrs = true;
    }
}
pub(crate) unsafe fn scp_publish(dev: *mut b::device, sensors: bool) -> super::Res {
    // Probe owns the module-static callbacks until registration succeeds.
    QUEUE.init(c"scp_audio_status")?;
    unsafe {
        let group = GROUP.ptr();
        if sensors {
            init_group(
                group,
                &[c"result", c"streaming"],
                &[result_show, streaming_show],
                None,
            );
        } else if profile::LAB {
            init_group(
                group,
                &[c"result", c"handoff", c"measure"],
                &[result_show, handoff_show],
                Some(measure_store),
            );
        } else {
            init_group(group, &[c"result"], &[result_show], None);
        }
        super::check(devm_device_add_group(dev, group))?;
        device_set_wakeup_capable(dev, true);
        if let Err(e) = super::check(device_set_wakeup_enable(dev, true)) {
            device_set_wakeup_capable(dev, false);
            return Err(e);
        }
        FreezableWork::init(RECONCILE.ptr(), super::hf::scp_reconcile);
        LAST.store(1, Ordering::Release);
        PENDING.store(-1, Ordering::Release);
        PANEL.store(false, Ordering::Release);
        (*PM_NB.ptr()).notifier_call = Some(super::hf::scp_pm);
        (*DISPLAY_NB.ptr()).notifier_call = Some(display);
        if let Err(e) = super::check(register_pm_notifier(PM_NB.ptr())) {
            drain(dev);
            return Err(e);
        }
        if let Err(e) = super::check(bus::chopin_bus_disp_register_notifier(DISPLAY_NB.ptr())) {
            unregister_pm_notifier(PM_NB.ptr());
            drain(dev);
            return Err(e);
        }
        if let Err(e) = super::check(AUDIO.register(dev)) {
            stop_notifiers();
            drain(dev);
            return Err(e);
        }
        profile::lab_info!("SCP registered, sensors={}\n", sensors);
        Ok(())
    }
}

// Neither blocking notifier may outlive ACTIVE or queue work after drain.
pub(super) unsafe fn stop_notifiers() {
    unsafe {
        bus::chopin_bus_disp_unregister_notifier(DISPLAY_NB.ptr());
        unregister_pm_notifier(PM_NB.ptr());
    }
}

unsafe fn drain(dev: *mut b::device) {
    unsafe {
        FreezableWork::drain(RECONCILE.ptr());
        device_set_wakeup_enable(dev, false);
        device_set_wakeup_capable(dev, false);
    }
}

pub(crate) unsafe fn scp_unpublish(dev: *mut b::device) {
    scp_status(super::ENODEV);
    unsafe {
        AUDIO.unregister();
        drain(dev);
    }
}
