// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 ISP6s, image engines and legacy camera memory interface.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/cam_isp.rs"]
#[allow(unreachable_pub)] // Public host API, internal to this DDK module.
mod cam_isp;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;

mod abi;
#[path = "../../core/chopin_bus/api.rs"]
mod bus;
mod cmdq;
mod dip;
mod iova;
mod isp;
#[path = "../../kmi/mod.rs"]
mod kmi;
mod mdp;
mod power;
mod seninf;

use cam_isp::*;
use core::{
    ffi::{c_char, c_void, CStr},
    mem::{self, size_of},
    ptr::{self, null_mut},
    sync::atomic::{AtomicBool, AtomicU32, Ordering::*},
};
use kernel::{bindings as b, error, prelude::*};
use kmi::work::FreezableWork;
use kmi::{
    platform as p,
    sync::{Mutex, Storage},
};

module! {
    type: Camera,
    name: "chopin_cam_isp",
    authors: ["Chopin"],
    description: "K10A ISP6s, DIP, MSS/MSF, RSC, GCE-M and camera DMA heaps",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-camera-id-v1","of:N*T*Cxiaomi,chopin-camera-id-v1C*"],
}

#[used]
#[link_section = ".modinfo"]
static DMA_NS: [u8; 18] = *b"import_ns=DMA_BUF\0";

type Ret<T = ()> = core::result::Result<T, i32>;
const INVALID: i32 = -22;
const RANGE: i32 = -34;
const FAULT: i32 = -14;
const NO_DEV: i32 = -19;
const AGAIN: i32 = -11;
const NOMEM: i32 = -12;
const IO: i32 = -5;
const NOTTY: i32 = -25;
const BUSY: i32 = -16;
const TIMEOUT: i32 = -110;
const UNSUPPORTED: i32 = -95;
const NOENT: i32 = -2;

fn check(rc: i32) -> Ret {
    if rc < 0 {
        Err(rc)
    } else {
        Ok(())
    }
}
fn errno(rc: Ret) -> i32 {
    rc.err().unwrap_or(0)
}
unsafe fn checked<T>(p: *mut T) -> Ret<*mut T> {
    unsafe {
        if p.is_null() {
            Err(NOMEM)
        } else if b::IS_ERR(p.cast()) {
            Err(b::PTR_ERR(p.cast()) as i32)
        } else {
            Ok(p)
        }
    }
}

#[allow(improper_ctypes)]
unsafe extern "C" {
    // Android 17 enables CONFIG_SLAB_BUCKETS: the second argument is
    // kmem_buckets *, including for ordinary kvmalloc_node_align callers.
    fn __kvmalloc_node_noprof(
        bytes: usize,
        buckets: *mut c_void,
        align: usize,
        flags: u32,
        node: i32,
    ) -> *mut c_void;
    fn kvfree(p: *const c_void);
    fn ktime_get_mono_fast_ns() -> u64;
    fn register_pm_notifier(nb: *mut b::notifier_block) -> i32;
    fn unregister_pm_notifier(nb: *mut b::notifier_block) -> i32;
    fn __flush_workqueue(wq: *mut b::workqueue_struct);
    fn devm_of_platform_populate(dev: *mut b::device) -> i32;
    fn wakeup_source_register(dev: *mut b::device, name: *const c_char) -> *mut c_void;
    fn wakeup_source_unregister(ws: *mut c_void);
    fn __pm_stay_awake(ws: *mut c_void);
    fn __pm_relax(ws: *mut c_void);
    fn chopin_cam_sensor_get_active() -> i32;
    fn of_find_node_opts_by_path(
        path: *const c_char,
        opts: *mut *const c_char,
    ) -> *mut b::device_node;
    fn of_device_is_available(node: *const b::device_node) -> bool;
}

// Only zero-valid C-layout storage. Never instantiate a frame, command list,
// file context or register batch on the kernel stack.
unsafe fn alloc<T>(n: usize) -> Ret<*mut T> {
    unsafe {
        let len = size_of::<T>().checked_mul(n).ok_or(RANGE)?;
        if len == 0 || len > isize::MAX as usize {
            return Err(INVALID);
        }
        checked(
            __kvmalloc_node_noprof(
                len,
                null_mut(),
                mem::align_of::<T>(),
                b::GFP_KERNEL | b::__GFP_ZERO,
                -1,
            )
            .cast(),
        )
    }
}
unsafe fn free<T>(p: *mut T) {
    unsafe { kvfree(p.cast()) }
}
unsafe fn copy_in<T>(dst: *mut T, arg: usize, n: usize) -> Ret {
    unsafe {
        if b::copy_from_user(dst.cast(), arg as _, n) != 0 {
            Err(FAULT)
        } else {
            Ok(())
        }
    }
}
unsafe fn copy_out<T>(arg: usize, src: *const T, n: usize) -> Ret {
    unsafe {
        if b::copy_to_user(arg as _, src.cast(), n) != 0 {
            Err(FAULT)
        } else {
            Ok(())
        }
    }
}
unsafe fn words<const N: usize>(arg: usize) -> Ret<[u32; N]> {
    let mut w = [0; N];
    unsafe {
        copy_in(w.as_mut_ptr(), arg, N * 4)?;
    }
    Ok(w)
}
fn wide(w: &[u32], i: usize) -> usize {
    w[i] as usize | (w[i + 1] as usize) << 32
}
unsafe fn put<T>(arg: usize, v: &T) -> Ret {
    unsafe { copy_out(arg, v, size_of::<T>()) }
}

#[derive(Clone, Copy)]
struct Reg(*mut c_void, usize);
impl Reg {
    unsafe fn map(dev: *mut b::device, pa: u32, size: usize) -> Ret<Self> {
        unsafe {
            Ok(Self(
                checked(b::devm_ioremap(dev, pa as _, size as _))?,
                size,
            ))
        }
    }
    unsafe fn read(self, o: usize) -> u32 {
        unsafe { b::readl(self.0.add(o)) }
    }
    unsafe fn write(self, o: usize, val: u32) {
        unsafe { b::writel(val, self.0.add(o)) }
    }
    unsafe fn poll(self, o: usize, mask: u32, val: u32, us: u64) -> Ret {
        unsafe {
            let start = ktime_get_mono_fast_ns();
            while self.read(o) & mask != val {
                let elapsed = ktime_get_mono_fast_ns().wrapping_sub(start);
                if elapsed >= us.saturating_mul(1000) {
                    return Err(TIMEOUT);
                }
                if elapsed < 20_000 {
                    core::hint::spin_loop();
                } else {
                    b::usleep_range_state(5, 15, b::TASK_UNINTERRUPTIBLE);
                }
            }
            Ok(())
        }
    }
}

impl ImageIo for Reg {
    fn read(&self, offset: usize) -> Ret<u32> {
        // SAFETY: only mapped engine windows are handed to the core.
        unsafe { kmi::io::MmioRegion::new(self.0, self.1) }.read32(offset)
    }
    fn write(&self, offset: usize, value: u32) -> Ret {
        unsafe { kmi::io::MmioRegion::new(self.0, self.1) }.write32(offset, value)
    }
    fn poll(&self, offset: usize, mask: u32, want: u32, us: u64) -> Ret {
        if offset & 3 != 0 || offset.checked_add(4).is_none_or(|end| end > self.1) {
            return Err(INVALID);
        }
        unsafe { (*self).poll(offset, mask, want, us) }
    }
}

static WAIT: kmi::wait::WaitQueue = kmi::wait::WaitQueue::new();
fn notify() {
    WAIT.wake_all();
}
fn wait(ms: u32, mut ready: impl FnMut() -> bool) -> Ret {
    let ticks = unsafe { b::__msecs_to_jiffies(ms) } as isize;
    WAIT.wait(Some(ticks), || ready().then_some(()))?
        .ok_or(FAULT)
}

// Published once before driver registration. Job workers and hard IRQs never
// acquire the session mutex. They use job-owned snapshots or atomic status.
struct Locked {
    power: Power,
    users: [u32; NAMES.len()],
    votes: [u32; 2],
    mclks: u32,
    ccu: bool,
    isp: isp::State,
    dip: dip::State,
    dma: iova::State,
    mdp: mdp::Engine,
}
struct CameraLock {
    mutex: Mutex,
    data: Storage<Locked>,
    ready: AtomicBool,
}
impl CameraLock {
    // Called only during module initialization, before any callback.
    unsafe fn init(&'static self) {
        unsafe {
            self.mutex.init(c"chopin_isp");
            // All other fields are zero-valid counters, arrays and raw pointers.
            (&raw mut (*self.data.ptr()).power).write(Power::default());
            self.ready.store(true, Release);
        }
    }
    fn with<T>(&'static self, f: impl FnOnce(&mut Locked) -> Ret<T>) -> Ret<T> {
        if !self.ready.load(Acquire) {
            return Err(NO_DEV);
        }
        // SAFETY: the release above published a pinned initialized mutex and
        // value. The closure cannot return a borrow of the protected state.
        unsafe { self.mutex.with(|| f(&mut *self.data.ptr())) }
    }
}
static LOCK: CameraLock = CameraLock {
    mutex: Mutex::new(),
    data: Storage::zeroed(),
    ready: AtomicBool::new(false),
};
static ONLINE: AtomicBool = AtomicBool::new(false);
static FAILED: AtomicBool = AtomicBool::new(false);
static DEV: Storage<*mut b::device> = Storage::zeroed();
static NODES: Storage<[b::miscdevice; NAMES.len()]> = Storage::zeroed();
static FOPS: Storage<b::file_operations> = Storage::zeroed();
// If a hardware reset cannot stop DMA, keep the DMA devices, mappings
// and their clock provider alive until a board reset.
unsafe fn dma_stalled() {
    unsafe {
        if !FAILED.swap(true, AcqRel) {
            b::__module_get((*FOPS.ptr()).owner);
            pr_err!("DMA did not quiesce; retaining camera resources until reboot\n");
        }
    }
}
static WAKE: Storage<[*mut c_void; 2]> = Storage::zeroed();
const NAMES: [&CStr; 7] = [
    c"camera-isp",
    c"camera-dip",
    c"camera-mfb",
    c"camera-rsc",
    c"mtk_mdp",
    c"ion",
    c"seninf",
];

struct File {
    node: usize,
    ion: iova::Client,
    image: dip::Client,
    mdp: mdp::Client,
}
unsafe fn vote(st: &mut Locked, node: usize, on: u32) -> Ret {
    unsafe {
        let v = &mut st.votes[node];
        match on {
            1 => {
                *v = v.checked_add(1).ok_or(RANGE)?;
                if *v == 1 {
                    __pm_stay_awake((*WAKE.ptr())[node])
                }
            }
            0 => {
                if *v > 0 {
                    *v -= 1;
                    if *v == 0 {
                        __pm_relax((*WAKE.ptr())[node])
                    }
                }
            }
            _ => return Err(INVALID),
        }
        Ok(())
    }
}
unsafe fn transition<T>(f: impl FnOnce() -> T) -> T {
    unsafe {
        bus::chopin_bus_codec_transition_lock();
        let v = f();
        bus::chopin_bus_codec_transition_unlock();
        v
    }
}
unsafe extern "C" fn prepare_codec() -> i32 {
    // Called by the codec, possibly inside its own transition.
    if !ONLINE.load(Acquire) {
        return NO_DEV;
    }
    errno(power::codec_ready())
}
unsafe extern "C" fn owner() -> *mut b::module {
    unsafe { (*FOPS.ptr()).owner }
}
static CAMERA: bus::Camera = bus::Camera {
    owner,
    prepare_codec,
    ccu_power: iova::ccu_power,
    ccu_lookup: iova::chopin_cam_isp_ccu_lookup,
    ccu_put: iova::ccu_put,
};

unsafe extern "C" fn open(_: *mut b::inode, file: *mut b::file) -> i32 {
    unsafe {
        errno(LOCK.with(|st| {
            if !ONLINE.load(Acquire) {
                return Err(NO_DEV);
            }
            if st.power.prepared() {
                return Err(AGAIN);
            }
            let node = (0..NAMES.len())
                .find(|&i| ptr::eq((*file).private_data, (&raw mut (*NODES.ptr())[i]).cast()))
                .ok_or(NO_DEV)?;
            let users = st.users[node].checked_add(1).ok_or(RANGE)?;
            let f = alloc::<File>(1)?;
            (*f).node = node;
            if st.users[node] == 0 {
                let rc = match node {
                    ISP | DIP | MFB | RSC => dip::start(st, node),
                    SENINF => power::get(st),
                    _ => Ok(()),
                };
                if let Err(e) = rc {
                    free(f);
                    return Err(e);
                }
            }
            st.users[node] = users;
            (*file).private_data = f.cast();
            Ok(())
        }))
    }
}
unsafe extern "C" fn release(_: *mut b::inode, file: *mut b::file) -> i32 {
    unsafe {
        errno(LOCK.with(|st| {
            let f = (*file).private_data.cast::<File>();
            let node = (*f).node;
            if matches!(node, MFB | RSC) {
                dip::release(st, &mut (*f).image)
            }
            let users = st.users.get_mut(node).ok_or(INVALID)?;
            *users = users.checked_sub(1).ok_or(INVALID)?;
            let last = *users == 0;
            let retained = node == MDP && mdp::release(st, &mut (*f).mdp);
            if last {
                if node < 2 && st.votes[node] != 0 {
                    __pm_relax((*WAKE.ptr())[node]);
                    st.votes[node] = 0;
                }
                if node <= RSC {
                    dip::stop(st, node)
                }
                if node == MDP {
                    mdp::shutdown(st)
                }
                if node == SENINF {
                    seninf::stop(st)
                }
            }
            iova::release(st, &mut (*f).ion);
            if !retained {
                free(f);
            }
            iova::reclaim(st);
            Ok(())
        }))
    }
}
unsafe extern "C" fn ioctl(file: *mut b::file, cmd: u32, arg: usize) -> isize {
    unsafe {
        let f = (*file).private_data.cast::<File>();
        let node = (*f).node;
        let Some((nr, size)) = decode(node, cmd) else {
            return NOTTY as isize;
        };
        let rc = match (node, nr) {
            // VFS pins private_data through ioctl. Only borrow the ION client under LOCK.
            (ION, _) => iova::ioctl(&raw mut (*f).ion, nr, size, arg),
            (ISP, 3) => isp::wait_irq(arg),
            (DIP, 3 | 6) => dip::wait_or_queue(nr, arg),
            (MFB, 10 | 11) | (RSC, 5) => dip::wait_irq(&raw mut (*f).image, node, nr, arg),
            _ => LOCK.with(|st| {
                if st.power.prepared() {
                    return Err(AGAIN);
                }
                match node {
                    ISP => isp::ioctl(st, &mut (*f).ion, nr, size, arg),
                    DIP | MFB | RSC => {
                        dip::ioctl(st, &raw mut (*f).image, &mut (*f).ion, node, nr, size, arg)
                    }
                    MDP => mdp::ioctl(st, &mut (*f).mdp, nr, arg),
                    SENINF => seninf::ioctl(st, nr, arg),
                    _ => Err(NOTTY),
                }
            }),
        };
        errno(rc) as isize
    }
}

static DRIVER: Storage<b::platform_driver> = Storage::zeroed();
static MATCH: p::Matches<2> = p::Matches::new([c"xiaomi,chopin-camera-id-v1", c""]);
unsafe fn unpublish(count: usize) {
    unsafe {
        for i in (0..count).rev() {
            b::misc_deregister(&raw mut (*NODES.ptr())[i]);
        }
        for i in 0..2 {
            let w = &mut (*WAKE.ptr())[i];
            if !w.is_null() {
                wakeup_source_unregister(*w);
                *w = null_mut()
            }
        }
    }
}
unsafe fn probe_inner(pd: *mut b::platform_device) -> Ret {
    unsafe {
        let dev = &raw mut (*pd).dev;
        *DEV.ptr() = dev;
        power::setup(dev)?;
        isp::setup(pd)?;
        dip::setup(pd)?;
        mdp::setup(dev)?;
        check(devm_of_platform_populate(dev))?;
        for i in 0..2 {
            (*WAKE.ptr())[i] = wakeup_source_register(dev, NAMES[i].as_ptr());
            if (*WAKE.ptr())[i].is_null() {
                unpublish(0);
                return Err(NOMEM);
            }
        }
        for (i, name) in NAMES.iter().enumerate() {
            let node = &mut (*NODES.ptr())[i];
            node.minor = b::MISC_DYNAMIC_MINOR as _;
            // Android ueventd supplies system:camera ownership.
            node.mode = 0o660;
            node.name = name.as_ptr();
            node.fops = FOPS.ptr();
            node.parent = dev;
            let rc = b::misc_register(node);
            if rc < 0 {
                unpublish(i);
                return Err(rc);
            }
        }
        if let Err(e) = power::register_pm() {
            unpublish(NAMES.len());
            return Err(e);
        }
        ONLINE.store(true, Release);
        Ok(())
    }
}
unsafe extern "C" fn probe(pd: *mut b::platform_device) -> i32 {
    unsafe { errno(probe_inner(pd)) }
}
unsafe extern "C" fn remove(_: *mut b::platform_device) {
    unsafe {
        // Serialize the last possible idle enqueue with removal.
        let _ = LOCK.with(|st| {
            ONLINE.store(false, Release);
            mdp::stop_idle(st);
            Ok(())
        });
        power::unregister_pm();
        unpublish(NAMES.len());
        mdp::drain_idle();
    }
}
struct Camera;
impl kernel::Module for Camera {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            setup(owner.as_ptr()).map_err(error::Error::from_errno)?;
        }
        Ok(Self)
    }
}
unsafe fn setup(owner: *mut b::module) -> Ret {
    unsafe {
        LOCK.init();
        mdp::init_idle();
        WAIT.init(c"chopin_isp")?;
        let ops = &mut *FOPS.ptr();
        ops.owner = owner;
        ops.open = Some(open);
        ops.release = Some(release);
        ops.unlocked_ioctl = Some(ioctl);
        ops.compat_ioctl = Some(ioctl);
        ops.mmap = Some(isp::mmap);
        cmdq::register(owner)?;
        if let Err(e) = check(bus::chopin_bus_cam_register_ops(&CAMERA)) {
            cmdq::unregister();
            return Err(e);
        }
        let d = &mut *DRIVER.ptr();
        d.driver.name = c"chopin-isp6s".as_ptr();
        d.driver.of_match_table = MATCH.as_ptr();
        // VFS references pin the module, including across mmap. The fixed DT
        // parent and its DMA children are not hotpluggable.
        d.driver.suppress_bind_attrs = true;
        d.probe = Some(probe);
        d.remove = Some(remove);
        if let Err(e) = iova::register(owner) {
            bus::chopin_bus_cam_unregister_ops(&CAMERA);
            cmdq::unregister();
            return Err(e);
        }
        if let Err(e) = check(p::__platform_driver_register(d, owner)) {
            iova::unregister();
            bus::chopin_bus_cam_unregister_ops(&CAMERA);
            cmdq::unregister();
            return Err(e);
        }
        Ok(())
    }
}
impl Drop for Camera {
    fn drop(&mut self) {
        unsafe {
            bus::chopin_bus_cam_unregister_ops(&CAMERA);
            p::platform_driver_unregister(DRIVER.ptr());
            iova::unregister();
            cmdq::unregister();
        }
    }
}
