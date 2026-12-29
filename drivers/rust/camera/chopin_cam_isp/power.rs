// SPDX-License-Identifier: GPL-2.0-only
//! CAM, RAW, IPE and IMG power islands. MDP/DIS are shared parent domains;
//! the display driver owns those transitions.
use super::*;
use kmi::clk::*;

// These muxes feed the islands directly, before any LARB can be resumed.
const SOURCES: [&CStr; 10] = [
    c"img1", c"img2", c"ipe", c"dpe", c"cam", c"ccu", c"seninf", c"seninf1", c"seninf2", c"seninf3",
];

struct Registers {
    sources: [*mut b::clk; SOURCES.len()],
    spm: Reg,
    infra: Reg,
    top: Reg,
    pll: Reg,
    gate: [Reg; 8],
}
static HW: Storage<Registers> = Storage::zeroed();
// Closed admission and the CCF reference count share a single atomic word.
// CCF prepare may be nested inside a runtime PM call under LOCK.
const CLOSED: u32 = 1 << 31;
static CLOCKS: AtomicU32 = AtomicU32::new(CLOSED);
static PREPARING: AtomicBool = AtomicBool::new(false);
static PM: Storage<b::notifier_block> = Storage::zeroed();
const PM_SUSPEND_PREPARE: usize = 3;
const PM_POST_SUSPEND: usize = 4;
const NOTIFY_BAD: i32 = 0x8002;

pub(super) struct Io;
impl Io {
    fn reg(&self, bank: Bank) -> Option<Reg> {
        // SAFETY: all banks are mapped before the first file or PM callback.
        unsafe {
            match bank {
                Bank::Spm => Some((*HW.ptr()).spm),
                Bank::Infra => Some((*HW.ptr()).infra),
                Bank::Gate(i) => (*HW.ptr()).gate.get(i).copied(),
                Bank::Engine(i) => mdp::unit_reg(i),
            }
        }
    }
}
impl Fabric for Io {
    fn enable_sources(&self) -> hw_traits::HwResult {
        // SAFETY: setup acquires all devm handles before publication. Power
        // transitions run under the camera mutex in sleepable context.
        unsafe {
            let sources = &(*HW.ptr()).sources;
            for (i, &clk) in sources.iter().enumerate() {
                let rc = clk_prepare_enable(clk);
                if rc < 0 {
                    for &prev in sources[..i].iter().rev() {
                        clk_disable_unprepare(prev);
                    }
                    return Err(hw_traits::HwError::Errno(rc));
                }
            }
        }
        Ok(())
    }
    fn disable_sources(&self) {
        // SAFETY: the last session or idle handoff owns one complete vote.
        unsafe {
            for &clk in (*HW.ptr()).sources.iter().rev() {
                clk_disable_unprepare(clk);
            }
        }
    }
    fn read(&self, bank: Bank, off: usize) -> u32 {
        self.reg(bank)
            .map_or(u32::MAX, |reg| unsafe { reg.read(off) })
    }
    fn write(&self, bank: Bank, off: usize, value: u32) {
        if let Some(reg) = self.reg(bank) {
            unsafe { reg.write(off, value) }
        }
    }
    fn poll(&self, bank: Bank, off: usize, mask: u32, want: u32, us: u64) -> hw_traits::HwResult {
        unsafe {
            self.reg(bank)
                .ok_or(hw_traits::HwError::Invalid)?
                .poll(off, mask, want, us)
        }
        .map_err(hw_traits::HwError::Errno)
    }
}
fn live() -> bool {
    CLOCKS.load(Acquire) & CLOSED == 0
}
pub(super) fn preparing() -> bool {
    PREPARING.load(Acquire)
}
pub(super) fn codec_ready() -> Ret {
    cam_isp::codec_ready(&Io, FAILED.load(Acquire), preparing()).map_err(|e| e.to_errno())
}
pub(super) fn check_live() -> Ret {
    if preparing() {
        return Err(AGAIN);
    }
    cam_isp::check_live(&Io, live()).map_err(|e| e.to_errno())
}
pub(super) unsafe fn get(st: &mut Locked) -> Ret {
    unsafe {
        if FAILED.load(Acquire) {
            return Err(IO);
        }
        transition(|| {
            let result = st.power.get(&Io);
            if st.power.faulted() {
                FAILED.store(true, Release);
            }
            result.map_err(|e| e.to_errno())?;
            CLOCKS.fetch_and(!CLOSED, Release);
            Ok(())
        })
    }
}
// Complete the last close only after sensor, CCU and SMI users have left.
// Do not invoke a peer while holding the shared codec transition.
pub(super) unsafe fn put(st: &mut Locked) {
    unsafe {
        if FAILED.load(Acquire) {
            return;
        }
        if st.power.last() {
            if st.power.retain_last().is_err() {
                FAILED.store(true, Release);
                return;
            }
            retry_close(st);
        } else if st.power.put(&Io).is_err() {
            FAILED.store(true, Release);
        }
    }
}
pub(super) unsafe fn retry_close(st: &mut Locked) {
    unsafe {
        if FAILED.load(Acquire) || !st.power.retained() {
            return;
        }
        if chopin_cam_sensor_get_active() != 0
            || st.ccu
            || CLOCKS.compare_exchange(0, CLOSED, AcqRel, Acquire).is_err()
        {
            iova::schedule_reap(st);
            return;
        }
        if transition(|| st.power.put(&Io)).is_err() {
            FAILED.store(true, Release);
        }
    }
}

unsafe fn prepare_suspend(st: &mut Locked) -> Ret {
    unsafe {
        // Block new submissions with LOCK before draining accepted jobs. Neither
        // worker takes LOCK. Never wait for work under the codec transition.
        for queue in [st.mdp.wq, st.dip.worker] {
            if !queue.is_null() {
                __flush_workqueue(queue);
            }
        }
        if FAILED.load(Acquire) {
            return Err(IO);
        }
        // The idle callback also takes LOCK. Bypass its grace period without
        // waiting for it, even if another camera user still blocks suspend.
        if st.mdp.jobs != 0 {
            return Err(BUSY);
        }
        mdp::stop_idle(st);
        // CCU owns an explicit route vote until ARC is held in reset.
        let sensor = chopin_cam_sensor_get_active() != 0;
        let ccu = st.ccu;
        let camera = [ISP, DIP, MFB, RSC, SENINF]
            .iter()
            .any(|&n| st.users[n] != 0)
            || st.mclks != 0;
        if camera || sensor || ccu {
            return Err(BUSY);
        }
        // Cached IOVAs carry no power votes. Reclaim unreferenced
        // mappings and retry any retained last close under the CCF gate.
        iova::reclaim(st);
        if FAILED.load(Acquire) {
            return Err(IO);
        }
        if st.power.retained() {
            return Err(BUSY);
        }
        let users = Users {
            camera,
            sensor: chopin_cam_sensor_get_active() != 0,
            ccu: st.ccu,
            clocks: CLOCKS.load(Acquire) & !CLOSED != 0,
        };
        transition(|| {
            let result = st.power.prepare(&Io, users);
            if st.power.faulted() {
                FAILED.store(true, Release);
            }
            result.map_err(|e| e.to_errno())?;
            PREPARING.store(true, Release);
            Ok(())
        })
    }
}
unsafe extern "C" fn pm_notify(_: *mut b::notifier_block, event: usize, _: *mut c_void) -> i32 {
    unsafe {
        match event {
            PM_SUSPEND_PREPARE => {
                let result = cam_isp::drain_suspend(
                    || LOCK.with(|st| prepare_suspend(st)),
                    || b::usleep_range_state(10000, 11000, b::TASK_UNINTERRUPTIBLE),
                );
                if let Err(_e) = result {
                    if kmi::profile::LAB {
                        let _ = LOCK.with(|_st| {
                            kmi::profile::lab_info!(
                                "camera suspend refused ({}) isp={} dip={} mfb={} rsc={} seninf={} mclks={} jobs={} sensor={} ccu={} clocks={} retained={} active={}\n",
                                _e, _st.users[ISP], _st.users[DIP], _st.users[MFB], _st.users[RSC],
                                _st.users[SENINF], _st.mclks, _st.mdp.jobs, chopin_cam_sensor_get_active(),
                                _st.ccu as u32, CLOCKS.load(Acquire) & !CLOSED,
                                _st.power.retained(), _st.power.active()
                            );
                            Ok(())
                        });
                    }
                    return NOTIFY_BAD;
                }
            }
            PM_POST_SUSPEND => {
                let result = LOCK.with(|st| {
                    transition(|| {
                        let rc = st.power.post_suspend(&Io);
                        PREPARING.store(false, Release);
                        rc.map_err(|e| e.to_errno())
                    })
                });
                if result.is_err() {
                    pr_warn!("camera resume isolation mismatch\n");
                }
            }
            _ => (),
        }
        0
    }
}
pub(super) unsafe fn register_pm() -> Ret {
    unsafe {
        (*PM.ptr()).notifier_call = Some(pm_notify);
        (*PM.ptr()).priority = 0; // before display (-10)
        check(register_pm_notifier(PM.ptr()))
    }
}
pub(super) unsafe fn unregister_pm() {
    unsafe {
        unregister_pm_notifier(PM.ptr());
    }
}
pub(super) unsafe fn wait_seninf() -> Ret {
    unsafe {
        // DIS/MM protection can briefly return during the first display modeset.
        for attempt in 0..=200 {
            if live() && cam_isp::seninf_live(&Io) {
                return Ok(());
            }
            if attempt == 200 {
                break;
            }
            b::usleep_range_state(5000, 6000, b::TASK_UNINTERRUPTIBLE);
        }
        Err(-112)
    }
}

pub(super) unsafe fn isp_level_mhz() -> Ret<u32> {
    unsafe {
        if !(live() && cam_isp::seninf_live(&Io)) {
            return Err(IO);
        }
        // The receiver accepts only the firmware's UNIVPLL_D4 handoff.
        let h = HW.ptr();

        cam_isp::isp_level_mhz(
            (*h).top.read(0x30),
            (*h).pll.read(0x308),
            (*h).pll.read(0x30c),
        )
        .map_err(|e| e.to_errno())
    }
}

// 05-media.dtso clock cells, in phandle order. The island owns local
// RAW/IMG gates. Common MDP gates are independently voted by SMI/M4U.
const CLOCK_NAMES: [&CStr; 24] = [
    c"chopin_mdp_apb",
    c"chopin_mdp_smi1",
    c"chopin_mdp_smi2",
    c"chopin_mdp_gals",
    c"chopin_cam_apb",
    c"chopin_cam_larb13",
    c"chopin_cam_rawa_apb",
    c"chopin_cam_rawa_smi",
    c"chopin_cam_rawc_apb",
    c"chopin_cam_rawc_smi",
    c"chopin_cam_rawb_apb",
    c"chopin_cam_rawb_smi",
    c"chopin_cam_14_apb",
    c"chopin_cam_14_smi",
    c"chopin_cam_disp_infra",
    c"chopin_cam_disp_smi",
    c"chopin_cam_disp_gals",
    c"chopin_cam_disp_mmu",
    c"chopin_cam_img1_apb",
    c"chopin_cam_img1_smi",
    c"chopin_cam_img2_apb",
    c"chopin_cam_img2_smi",
    c"chopin_cam_ipe_apb",
    c"chopin_cam_ipe_smi",
];
#[repr(C)]
struct Gate {
    hw: clk_hw,
    id: usize,
    // CCF calls prepare only on the first user. Track the MDP bits we
    // changed, or one admission vote for a camera gate. DISP owns 14..18.
    restore: AtomicU32,
}
static OPS: Storage<clk_ops> = Storage::zeroed();
static CELLS: Storage<OneCell<{ CLOCK_NAMES.len() }>> = Storage::zeroed();
static GATES: Storage<[Gate; CLOCK_NAMES.len()]> = Storage::zeroed();
unsafe extern "C" fn prepare(hw: *mut clk_hw) -> i32 {
    unsafe {
        let g = hw.cast::<Gate>();
        let i = (*g).id;

        if (14..18).contains(&i) {
            return 0;
        }
        if i >= 4 {
            return match CLOCKS.fetch_update(AcqRel, Acquire, |v| {
                if v < CLOSED - 1 {
                    Some(v + 1)
                } else {
                    None
                }
            }) {
                Ok(_) => {
                    (*g).restore.store(1, Release);
                    0
                }
                Err(_) => -112,
            };
        }
        if !mdp_ready(&Io) {
            return -112;
        }
        let Some(gate) = SMI.get(i) else {
            return INVALID;
        };
        let restore = gate.snapshot(&Io);
        if let Err(e) = gate.ungate(&Io, restore) {
            let _ = gate.gate(&Io, restore);
            return e.to_errno();
        }
        (*g).restore.store(restore, Release);
        0
    }
}
unsafe extern "C" fn is_prepared(hw: *mut clk_hw) -> i32 {
    // SAFETY: hw is the first field of a registered, pinned Gate.
    unsafe { ((*hw.cast::<Gate>()).restore.load(Acquire) != 0) as i32 }
}
unsafe extern "C" fn unprepare(hw: *mut clk_hw) {
    unsafe {
        let g = hw.cast::<Gate>();
        let i = (*g).id;
        let restore = (*g).restore.swap(0, AcqRel);
        if restore == 0 {
            return;
        }
        if i >= 4 {
            if CLOCKS
                .fetch_update(AcqRel, Acquire, |v| {
                    if v > 0 && v < CLOSED {
                        Some(v - 1)
                    } else {
                        None
                    }
                })
                .is_err()
            {
                pr_warn!("camera clock vote mismatch\n");
            }
        } else if mdp_ready(&Io)
            && SMI
                .get(i)
                .is_none_or(|gate| gate.gate(&Io, restore).is_err())
        {
            pr_warn!("MDP clock restore timed out\n");
        }
    }
}
pub(super) unsafe fn setup(dev: *mut b::device) -> Ret {
    unsafe {
        let h = HW.ptr();
        for (i, name) in SOURCES.iter().enumerate() {
            (*h).sources[i] = checked(devm_clk_get(dev, name.as_ptr()))?;
        }
        (*h).spm = Reg::map(dev, 0x10006000, 4096)?;
        (*h).infra = Reg::map(dev, 0x10001000, 4096)?;
        (*h).top = Reg::map(dev, 0x10000000, 4096)?;
        (*h).pll = Reg::map(dev, 0x1000c000, 0xe00)?;
        for (i, addr) in [
            0x1a000000, 0x1a04f000, 0x1a06f000, 0x1a08f000, 0x1b000000, 0x15820000, 0x15020000,
            0x1f000000,
        ]
        .into_iter()
        .enumerate()
        {
            (*h).gate[i] = Reg::map(dev, addr, 4096)?;
        }
        (*OPS.ptr()).prepare = Some(prepare);
        (*OPS.ptr()).is_prepared = Some(is_prepared);
        (*OPS.ptr()).unprepare = Some(unprepare);
        CELLS.ptr().write(OneCell::new());
        for (i, name) in CLOCK_NAMES.iter().enumerate() {
            let mut init: clk_init_data = mem::zeroed();
            init.name = name.as_ptr();
            init.ops = OPS.ptr();
            let g = GATES.ptr().cast::<Gate>().add(i);
            (*g).id = i;
            (*g).hw.init = &init;
            check(devm_clk_hw_register(dev, g.cast()))?;
            (*CELLS.ptr()).set(i, g.cast())?;
        }
        check(devm_of_clk_add_hw_provider(
            dev,
            Some(of_clk_hw_onecell_get),
            (*CELLS.ptr()).as_data_ptr(),
        ))
    }
}
