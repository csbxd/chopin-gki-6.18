// SPDX-License-Identifier: GPL-2.0-only
//! GCE-M thread 12. Command records are copied once; userspace never supplies
//! a packet, a physical register address or a readback DMA destination.
use super::*;
use cmdq::*;

pub(super) struct Engine {
    provider: *const bus::Mdp,
    client: *mut cmdq_client,
    pub(super) wq: *mut b::workqueue_struct,

    seq: u64,
    pub(super) jobs: usize,
    active: bool,
    idle_since: u64,
    retained: *mut Client,
}

// Only open files can start a grace period. Removal closes admission under
// LOCK and drains the callback before the platform driver can unload.
static MDP_IDLE: Storage<FreezableWork> = Storage::zeroed();

pub(super) unsafe fn init_idle() {
    unsafe { FreezableWork::init(MDP_IDLE.ptr(), idle) }
}

pub(super) unsafe fn drain_idle() {
    unsafe { FreezableWork::drain(MDP_IDLE.ptr()) }
}

unsafe extern "C" fn idle(_: *mut b::work_struct) {
    let _ = LOCK.with(|st| unsafe {
        // Nonblocking cancellation may have raced this callback waiting on LOCK.
        let elapsed = ktime_get_mono_fast_ns().saturating_sub(st.mdp.idle_since);
        update_idle(st, Some(elapsed));
        Ok(())
    });
}

pub(super) unsafe fn stop_idle(st: &mut Locked) {
    unsafe { update_idle(st, None) }
}

unsafe fn update_idle(st: &mut Locked, elapsed: Option<u64>) {
    unsafe {
        let grace = elapsed.filter(|_| st.users[MDP] != 0 && ONLINE.load(Acquire));
        match mdp_idle(st.mdp.active, st.mdp.jobs, FAILED.load(Acquire), grace) {
            MdpIdle::Keep => (),
            MdpIdle::DelayMs(ms) => {
                FreezableWork::schedule(MDP_IDLE.ptr(), b::__msecs_to_jiffies(ms) as usize);
            }
            MdpIdle::Deactivate => {
                FreezableWork::cancel(MDP_IDLE.ptr());
                st.mdp.active = false;
                iova::deactivate(st, MDP);
            }
        }
    }
}

struct Registers {
    gce: Reg,
    units: [Reg; 42],
}
pub(super) unsafe fn unit_reg(i: usize) -> Option<Reg> {
    unsafe { (*HW.ptr()).units.get(i).copied() }
}
static HW: Storage<Registers> = Storage::zeroed();
struct Slot {
    count: usize,
    bytes: usize,
    cpu: *mut u32,
    dma: u64,
}
pub(crate) struct Client {
    slots: *mut [Slot; SLOT_COUNT],
    jobs: *mut Job,
}
#[repr(C)]
struct Job {
    work: b::work_struct,
    next: *mut Job,
    id: u64,
    pkt: *mut cmdq_pkt,
    gce: *const Gce,
    client: *mut cmdq_client,
    v1: Slot,
    pins: iova::Pins,
    result: i32,
    dip: u32,
    stalled: bool,
}
unsafe fn ops(st: &Locked) -> &Gce {
    unsafe { &*(*st.mdp.provider).gce.cast() }
}
pub(crate) unsafe fn setup(dev: *mut b::device) -> Ret {
    unsafe {
        (*HW.ptr()).gce = Reg::map(dev, 0x10318000, 0x4000)?;
        for i in 0..42 {
            (*HW.ptr()).units[i] = Reg::map(dev, unit(i as u16).ok_or(INVALID)?, 4096)?
        }
        Ok(())
    }
}
unsafe fn start(st: &mut Locked) -> Ret {
    unsafe {
        if FAILED.load(Acquire) {
            return Err(IO);
        }
        if !st.mdp.provider.is_null() {
            return Ok(());
        }
        // The base overlay may explicitly disable the GCE-M mailbox. Do not
        // call the vendor constructor (which dumps the stack) in that case.
        let np = of_find_node_opts_by_path(c"/gce_mbox_m@10318000".as_ptr(), null_mut());
        if np.is_null() || !of_device_is_available(np) {
            return Err(NO_DEV);
        }
        let provider = bus::chopin_bus_mdp_get();
        if provider.is_null() {
            return Err(NO_DEV);
        }
        let g = &*(*provider).gce.cast::<Gce>();
        let cl = (g.create)(*DEV.ptr(), 0);
        if cl.is_null() || b::IS_ERR(cl.cast()) {
            bus::chopin_bus_mdp_put(provider);
            return Err(if cl.is_null() {
                NO_DEV
            } else {
                b::PTR_ERR(cl.cast()) as i32
            });
        }
        let wq = alloc_workqueue_noprof(c"chopin_mdp".as_ptr(), 0x2001a, 1);
        if wq.is_null() {
            (g.destroy)(cl);
            bus::chopin_bus_mdp_put(provider);
            return Err(NOMEM);
        }
        st.mdp.provider = provider;
        st.mdp.client = cl;
        st.mdp.wq = wq;
        Ok(())
    }
}
pub(crate) unsafe fn shutdown(st: &mut Locked) {
    unsafe {
        // Last close may have no jobs of its own but still own an idle vote.
        stop_idle(st);
        if st.mdp.provider.is_null() || !st.mdp.retained.is_null() {
            return;
        }
        destroy_workqueue(st.mdp.wq);
        (ops(st).destroy)(st.mdp.client);
        bus::chopin_bus_mdp_put(st.mdp.provider);
        st.mdp.provider = ptr::null();
        st.mdp.client = null_mut();
        st.mdp.wq = null_mut()
    }
}
unsafe fn alloc_slot(st: &mut Locked, s: &mut Slot, count: usize) -> Ret {
    unsafe {
        let bytes = count.checked_mul(4).ok_or(RANGE)?;
        s.cpu = checked(dma_alloc_attrs(
            device(st.mdp.client),
            bytes,
            &mut s.dma,
            b::GFP_KERNEL | b::__GFP_ZERO,
            0,
        ))?
        .cast();
        s.bytes = bytes;
        s.count = count;
        Ok(())
    }
}
unsafe fn drop_slot(st: &mut Locked, s: &mut Slot) {
    unsafe {
        if !s.cpu.is_null() {
            dma_free_attrs(device(st.mdp.client), s.bytes, s.cpu.cast(), s.dma, 0);
            s.cpu = null_mut();
            s.count = 0
        }
    }
}
unsafe fn readback(c: &Client, count: u32, ids: usize, out: usize) -> Ret {
    unsafe {
        if count == 0 || count > MAX_DUMP {
            return Ok(());
        }
        flush(c);
        if stalled(c) {
            return Err(IO);
        }
        for i in 0..count as usize {
            let id = words::<1>(ids.wrapping_add(4 * i))?[0];
            let (s, idx) = slot(c, id)?;
            put(out.wrapping_add(4 * i), &s.cpu.add(idx).read_volatile())?;
        }
        Ok(())
    }
}
unsafe fn slot(c: &Client, id: u32) -> Ret<(&Slot, usize)> {
    unsafe {
        let s = c
            .slots
            .as_ref()
            .ok_or(INVALID)?
            .get((id >> 16) as usize)
            .ok_or(INVALID)?;
        let idx = (id & 65535) as usize;
        if idx >= s.count {
            return Err(INVALID);
        }
        Ok((s, idx))
    }
}
unsafe fn flush(c: &Client) {
    unsafe {
        let mut j = c.jobs;
        while !j.is_null() {
            b::flush_work(j.cast());
            j = (*j).next;
        }
    }
}
// Use only after flushing every job in the file.
unsafe fn stalled(c: &Client) -> bool {
    unsafe {
        let mut j = c.jobs;
        while !j.is_null() {
            if (*j).stalled {
                return true;
            }
            j = (*j).next;
        }
        false
    }
}
unsafe fn free_job(st: &mut Locked, j: *mut Job) {
    unsafe {
        if !(*j).pkt.is_null() {
            (ops(st).free)((*j).pkt)
        }
        drop_slot(st, &mut (*j).v1);
        (*j).pins.clear(st);
        free(j);
        st.mdp.jobs = st.mdp.jobs.saturating_sub(1);
        if st.mdp.jobs == 0 {
            st.mdp.idle_since = ktime_get_mono_fast_ns();
            update_idle(st, Some(0));
        }
    }
}
pub(crate) unsafe fn release(st: &mut Locked, c: &mut Client) -> bool {
    unsafe {
        flush(c);
        let mut link = &raw mut c.jobs;
        while !(*link).is_null() {
            let j = *link;
            if (*j).stalled {
                link = &raw mut (*j).next;
            } else {
                *link = (*j).next;
                free_job(st, j);
            }
        }
        if !c.jobs.is_null() {
            // The packet can still address any readback slot in this file.
            // Keep the file, provider, mailbox, packet and DMA pins together.
            st.mdp.retained = c;
            return true;
        }
        if let Some(slots) = c.slots.as_mut() {
            for s in slots {
                drop_slot(st, s)
            }
            free(c.slots);
        }
        false
    }
}
unsafe fn run(j: *mut Job) -> Ret {
    unsafe {
        let h = HW.ptr();
        if FAILED.load(Acquire) {
            return Err(IO);
        }
        power::check_live()?;
        let g = &*(*j).gce;
        let cl = (*j).client;
        (g.enable)(cl);
        let mut held = [0u32; 5];
        let rc = (|| {
            for (i, gate) in PACKET_GATES.iter().enumerate() {
                held[i] = gate.snapshot(&power::Io);
                gate.ungate(&power::Io, held[i]).map_err(|e| e.to_errno())?;
            }
            let mut err = (g.flush)((*j).pkt);
            let thread = 0x104 + 12 * 0x80;
            if err == 0 && (*h).gce.poll(thread, 1, 0, 10000).is_err() {
                err = TIMEOUT;
            }
            if err != 0 {
                cmdq_mbox_stop(cl);
                (*j).stalled = (*h).gce.poll(thread, 1, 0, 10000).is_err();
            }
            for n in 0..4 {
                if (*h).units[1 + n].read(0) & 1 != 0 || (*h).units[17 + n].read(0x7c) & 1 != 0 {
                    (*j).stalled = true
                }
            }
            for n in 0..8 {
                if (*h).units[31].read(0x20 + 0x20 * n) & 1 != 0 {
                    (*j).stalled = true
                }
            }
            if (*h).units[36].read(0) | (*h).units[40].read(0) != 0 {
                (*j).stalled = true
            }
            if (*j).stalled || err != 0 {
                dip::capture_error((*j).dip);
            }
            if (*j).stalled {
                dma_stalled();
                return Err(IO);
            }
            check(err)
        })();
        if !(*j).stalled {
            let mut failed = false;
            for (i, gate) in PACKET_GATES.iter().enumerate().rev() {
                failed |= gate.gate(&power::Io, held[i]).is_err();
            }
            (g.disable)(cl);
            if failed {
                return Err(IO);
            }
        }
        rc
    }
}
unsafe extern "C" fn worker(work: *mut b::work_struct) {
    unsafe {
        let j = kernel::container_of!(work, Job, work);
        (*j).result = errno(transition(|| run(j)));
        dip::gce_done((*j).dip, (*j).result)
    }
}

unsafe fn packet(st: &mut Locked, j: *mut Job, c: &Client, records: &mut [Op]) -> Ret {
    unsafe {
        let g = &*(*j).gce;
        let pkt = (*j).pkt;
        let mut cleared = 0u128;
        let mut state = Validate::default();
        for op in records.iter() {
            if !valid(op) {
                return Err(INVALID);
            }
            if matches!(op.code, 3..=5) && event(op.off) {
                let bit = 1u128.wrapping_shl(op.off as u32);
                let ev = tables::DATA[op.off as usize];
                if !(0..512).contains(&ev) {
                    return Err(INVALID);
                }
                if cleared & bit == 0 {
                    check((g.clear)(pkt, ev as u16))?;
                    cleared |= bit
                }
            }
        }
        for op in records {
            let (e, o) = (op.engine, op.off);
            if op.code == 14 {
                continue;
            }
            if matches!(op.code, 3..=7) {
                let ev = *tables::DATA.get(o as usize).ok_or(INVALID)? as u16;
                check(match op.code {
                    3 => (g.wait)(pkt, ev),
                    4 => (g.wait_no_clear)(pkt, ev),
                    5 => (g.clear)(pkt, ev),
                    6 => cmdq_pkt_set_event(pkt, ev),
                    _ => cmdq_pkt_acquire_event(pkt, ev),
                })?;
                continue;
            }
            let addr = unit(e).ok_or(INVALID)?.checked_add(o as u32).ok_or(RANGE)?;
            if op.code == 8 {
                let ep = match e {
                    1..=4 | 17..=20 => 10 + ((e - 1) & 1) as usize,
                    32..=37 => 5,
                    38..=41 => 6,
                    _ => return Err(INVALID),
                };
                let end = e <= 4 && matches!(o, 0x100 | 0x108 | 0x110);
                op.value = (*j).pins.fd(st, op.value as i32, ep, op.mask, end)?;
                op.mask = u32::MAX;
                op.code = 0
            }
            check(match op.code {
                0 => {
                    state.write(op, |addr, len| (*j).pins.span(st, addr, len))?;
                    if matches!(e, 36 | 40) && o == 0 {
                        (*j).dip |= op.value & op.mask
                    }
                    (g.write)(pkt, addr, op.value, op.mask)
                }
                1 => {
                    let (s, idx) = slot(c, op.value)?;
                    move_word(pkt, addr, s.dma.checked_add((idx * 4) as u64).ok_or(RANGE)?)
                }
                2 => (g.poll)(pkt, addr, op.value, op.mask),
                9 => {
                    let src = read_address(op.value).ok_or(INVALID)?;
                    move_word(pkt, src, addr as u64)
                }
                _ => return Err(UNSUPPORTED),
            })?;
        }
        Ok(())
    }
}
unsafe fn submit(st: &mut Locked, c: &mut Client, arg: usize) -> Ret {
    unsafe {
        let w = words::<19>(arg)?;
        let n = w[2] as usize;
        if !submit_size(w[2], w[12], w[6]) {
            return Err(INVALID);
        }
        if w[18] & 255 != 0 {
            return Err(UNSUPPORTED);
        }
        start(st)?;
        let jobs = st.mdp.jobs.checked_add(1).ok_or(RANGE)?;
        let j = alloc::<Job>(1)?;
        FreezableWork::cancel(MDP_IDLE.ptr());
        if !st.mdp.active {
            if let Err(e) = iova::activate(st, MDP) {
                free(j);
                return Err(e);
            }
            st.mdp.active = true;
        }
        st.mdp.jobs = jobs;
        let rc = (|| {
            (*j).gce = ops(st);
            (*j).client = st.mdp.client;
            (*j).pkt = checked((ops(st).alloc)(st.mdp.client))?;
            let rec = alloc::<Op>(n)?;
            let rc = copy_in(rec, wide(&w, 0), n * 16)
                .and_then(|_| packet(st, j, c, core::slice::from_raw_parts_mut(rec, n)));
            free(rec);
            rc?;
            let list = wide(&w, 14);
            if w[12] != 0 && list != 0 {
                alloc_slot(st, &mut (*j).v1, w[12] as usize)?;
                for i in 0..(*j).v1.count {
                    let offset = i.checked_mul(4).ok_or(RANGE)?;
                    let meta = words::<1>(list.checked_add(offset).ok_or(FAULT)?)?[0];
                    if let Some(src) = read_address(meta) {
                        check(move_word(
                            (*j).pkt,
                            src,
                            (*j).v1.dma.checked_add(offset as u64).ok_or(RANGE)?,
                        ))?;
                    }
                }
            }
            st.mdp.seq = st.mdp.seq.wrapping_add(1).max(1);
            (*j).id = st.mdp.seq;
            (*j).next = c.jobs;
            put(arg.wrapping_add(64), &(*j).id)?;
            b::init_work_with_key(
                j.cast(),
                Some(worker),
                false,
                c"chopin_gce_m".as_ptr(),
                null_mut(),
            );
            if !b::queue_work_on(b::wq_misc_consts_WORK_CPU_UNBOUND as _, st.mdp.wq, j.cast()) {
                return Err(BUSY);
            }
            c.jobs = j;
            Ok(())
        })();
        if rc.is_err() {
            free_job(st, j)
        }
        rc
    }
}
pub(crate) unsafe fn ioctl(st: &mut Locked, c: &mut Client, nr: u32, arg: usize) -> Ret {
    unsafe {
        match nr {
            10 => put(arg, &1u32),
            11 => put(arg, &tables::DATA),
            20 => submit(st, c, arg),
            21 => {
                let w = words::<12>(arg)?;
                let id = wide(&w, 0) as u64;
                let mut link = &raw mut c.jobs;
                while !(*link).is_null() && (**link).id != id {
                    link = &raw mut (**link).next
                }
                let j = *link;
                if j.is_null() {
                    return Err(NOENT);
                }
                b::flush_work(j.cast());
                let rc = (*j).result;
                if (*j).stalled {
                    return Err(IO);
                }
                if rc == 0 {
                    let v1 = &(*j).v1;
                    if w[2] as usize != v1.count {
                        return Err(NOMEM);
                    }
                    let dest = wide(&w, 4);
                    if dest != 0 && v1.count != 0 {
                        copy_out(dest, v1.cpu, v1.count * 4)?;
                    }
                    readback(c, w[6], wide(&w, 8), wide(&w, 10))?
                }
                *link = (*j).next;
                free_job(st, j);
                check(rc)
            }
            22 => {
                let count = words::<1>(arg)?[0] as usize;
                if !(1..=4096).contains(&count) {
                    return Err(INVALID);
                }
                start(st)?;
                if c.slots.is_null() {
                    c.slots = alloc(1)?
                }
                let (idx, s) = (*c.slots)
                    .iter_mut()
                    .enumerate()
                    .find(|(_, s)| s.cpu.is_null())
                    .ok_or(-28)?;
                alloc_slot(st, s, count)?;
                let rc = put(arg.wrapping_add(4), &((idx as u32) << 16));
                if rc.is_err() {
                    drop_slot(st, s)
                }
                rc
            }
            23 => {
                let id = words::<2>(arg)?[1];
                if slot(c, id)?.1 != 0 {
                    return Err(INVALID);
                }
                flush(c);
                if stalled(c) {
                    return Err(IO);
                }
                drop_slot(st, &mut (*c.slots)[(id >> 16) as usize]);
                Ok(())
            }
            24 => {
                let w = words::<6>(arg)?;
                readback(c, w[0], wide(&w, 2), wide(&w, 4))
            }
            _ => Err(NOTTY),
        }
    }
}
