// SPDX-License-Identifier: GPL-2.0-only
//! ISP6s P2, multi-scale scaler/fusion and rolling shutter compensation.
use super::*;
use isp::bank;

static IRQ: AtomicU32 = AtomicU32::new(0);
static RSC_DONE: AtomicU32 = AtomicU32::new(0);
static RSC_STA: AtomicU32 = AtomicU32::new(0);
static DIP_STATUS: AtomicU32 = AtomicU32::new(0);
static FIRST_ERROR: AtomicU32 = AtomicU32::new(0);
static DUMP_INFO: [AtomicU32; 5] = [const { AtomicU32::new(u32::MAX) }; 5];
static DEBUG: AtomicU32 = AtomicU32::new(0);
pub(super) struct State {
    region: [u32; 2],
    dump: [*mut u8; 4],
    pub(super) worker: *mut b::workqueue_struct,
}
#[repr(C)]
struct Job {
    work: b::work_struct,
    engine: usize,
    frames: *mut u32,
    count: usize,
    exec: u32,
    signal: *const AtomicU32,
    result: i32,
    pins: iova::Pins,
}
struct Queue {
    cursor: Ring,
    jobs: [*mut Job; 32],
    signal: AtomicU32,
}
pub(crate) struct Client {
    queue: [Queue; 3],
    staged: *mut u32,
    expected: usize,
    received: usize,
}

unsafe extern "C" fn rsc_irq(_: i32, _: *mut c_void) -> b::irqreturn {
    unsafe {
        let Ok(r) = bank(RSC, 0) else {
            return b::irqreturn::IRQ_NONE;
        };
        if r.read(0x14) & 1 != 0 {
            r.write(4, 0);
            RSC_STA.store(r.read(0x100), Relaxed);
            RSC_DONE.store(1, Release);
            notify()
        }
        b::irqreturn::IRQ_HANDLED
    }
}
pub(crate) unsafe fn setup(pd: *mut b::platform_device) -> Ret {
    unsafe {
        let irq = b::platform_get_irq(pd, 12);
        check(irq)?;
        IRQ.store(irq as u32, Relaxed);
        check(kmi::irq::devm_request_irq(
            &raw mut (*pd).dev,
            irq as u32,
            Some(rsc_irq),
            0x90004,
            c"rsc".as_ptr(),
            IRQ.as_ptr().cast(),
        ))
    }
}

unsafe fn defaults(id: u32) -> Ret {
    unsafe {
        if !matches!(id, 1 | 5) {
            return Err(INVALID);
        }
        load_defaults(&bank(DIP, id)?)
    }
}
unsafe fn rsc_reset() -> Ret {
    unsafe { reset_rsc(&bank(RSC, 0)?) }
}
pub(crate) unsafe fn start(st: &mut Locked, node: usize) -> Ret {
    unsafe {
        iova::activate(st, node)?;
        let rc = match node {
            ISP => {
                isp::start();
                Ok(())
            }
            DIP => {
                DIP_STATUS.store(0, Release);
                for v in &DUMP_INFO {
                    v.store(u32::MAX, Release)
                }
                FIRST_ERROR.store(0, Release);
                transition(|| defaults(1).and_then(|_| defaults(5)))
            }
            _ => {
                if (st.dip.worker).is_null() {
                    st.dip.worker =
                        cmdq::alloc_workqueue_noprof(c"chopin_image".as_ptr(), 0x2001a, 1);
                }
                if (st.dip.worker).is_null() {
                    Err(NOMEM)
                } else if node == RSC {
                    b::enable_irq(IRQ.load(Relaxed));
                    Ok(())
                } else {
                    Ok(())
                }
            }
        };
        if rc.is_err() {
            iova::deactivate(st, node)
        }
        rc
    }
}
pub(crate) unsafe fn stop(st: &mut Locked, node: usize) {
    unsafe {
        match node {
            ISP => isp::stop(st),
            DIP => {
                // A direct register or mmap start may outlive the issuing
                // thread. Serialize the final idle check with GCE packets.
                transition(|| {
                    for id in [1, 5] {
                        if bank(DIP, id)
                            .and_then(|r| r.poll(0x1000, u32::MAX, 0, 500000))
                            .is_err()
                        {
                            dma_stalled();
                            break;
                        }
                    }
                });
                for p in &mut st.dip.dump {
                    free(mem::replace(p, null_mut()))
                }
                st.dip.region = [0; 2];
                kmi::sync::IrqLock::with(P2.ptr(), |slots| slots.fill(Package::Empty));
                notify()
            }
            RSC => {
                b::disable_irq(IRQ.load(Relaxed));
                let Ok(r) = bank(RSC, 0) else {
                    dma_stalled();
                    return;
                };
                r.write(0x10, 0);
                r.read(0x14);
                if r.read(4) & 1 != 0 && rsc_reset().is_err() {
                    dma_stalled()
                }
            }
            _ => (),
        }
        if node >= MFB && st.users[MFB] == 0 && st.users[RSC] == 0 {
            cmdq::destroy_workqueue(st.dip.worker);
            st.dip.worker = null_mut()
        }
        iova::deactivate(st, node)
    }
}
pub(crate) fn gce_done(mask: u32, rc: i32) {
    if rc != 0 {
        let _ = FIRST_ERROR.compare_exchange(0, 7, AcqRel, Relaxed);
    } else if mask != 0 {
        DIP_STATUS.fetch_or(mask, Release);
        notify()
    }
}

// Called on the GCE worker with the transition held and IMG clocks live.
pub(crate) unsafe fn capture_error(mask: u32) {
    unsafe {
        let Ok(r) = bank(DIP, 1) else { return };
        DUMP_INFO[1].store(r.read(0x200), Release);
        DUMP_INFO[2].store(r.read(4), Release);
        DUMP_INFO[3].store(r.read(0x470), Release);
        let cq = match mask.trailing_zeros() {
            0 => 0x1208,
            n @ 1..=18 => 0x1220 + 12 * (n - 1) as usize,
            _ => return,
        };
        DUMP_INFO[4].store(r.read(cq), Release);
    }
}

unsafe fn dump_buffer(st: &mut Locked, size: usize, arg: usize) -> Ret {
    unsafe {
        let mut w = [0u32; 6];
        copy_in(w.as_mut_ptr(), arg, size)?;
        let (data, len) = if size == 12 {
            (w[1] as usize, w[2] as usize)
        } else {
            (wide(&w, 2), w[4] as usize)
        };
        let i = w[0] as usize;
        let limit = *[0x20000usize, 0xc000, 0xc000, 0x1000]
            .get(i)
            .ok_or(INVALID)?;
        if data == 0 || len > limit {
            return Err(FAULT);
        }
        let copy = alloc::<u8>(len.max(1))?;
        if let Err(e) = copy_in(copy, data, len) {
            free(copy);
            return Err(e);
        }
        free(mem::replace(&mut st.dip.dump[i], copy));
        Ok(())
    }
}

// Wait predicates must not sleep. The GKI uses zero-initialized qspinlocks
// and Package::Empty has an all-zero representation.
static P2: Storage<kmi::sync::IrqLock<[Package; 512]>> = Storage::zeroed();
pub(crate) unsafe fn wait_or_queue(nr: u32, arg: usize) -> Ret {
    unsafe {
        if nr == 3 {
            let [id, _, mode, mask, _, ms] = words::<6>(arg)?;
            if id != 0 {
                return Err(INVALID);
            }
            return isp::consume(&DIP_STATUS, mask, mode, ms);
        }
        let [op, property, pid, caller, frames, cq, dup, burst, sec] = words::<9>(arg)?;
        if property != 0 || op > 6 {
            return Err(INVALID);
        }
        let key = [pid, caller, cq, dup, burst];
        if op == 1 || op == 4 {
            let ticks = b::__msecs_to_jiffies(sec.saturating_mul(1000)) as isize;
            return WAIT
                .wait(Some(ticks), || {
                    kmi::sync::IrqLock::with(P2.ptr(), |slots| package_wait(slots, op, key))
                })?
                .ok_or(FAULT)?;
        }
        kmi::sync::IrqLock::with(P2.ptr(), |slots| package_update(slots, op, key, frames))?;
        notify();
        Ok(())
    }
}
unsafe fn run_mfb(e: usize, w: &[u32]) -> Ret {
    unsafe {
        let rc = execute_mfb(&bank(MFB, e as u32)?, e, w);
        if rc == Err(TIMEOUT) {
            dma_stalled();
        }
        rc
    }
}
unsafe fn run_rsc(w: &mut [u32]) -> Ret {
    unsafe {
        let r = bank(RSC, 0)?;
        r.read(0x14);
        RSC_DONE.store(0, Release);
        start_rsc(&r, w)?;
        if wait(500, || RSC_DONE.load(Acquire) != 0).is_err() {
            if rsc_reset().is_err() {
                dma_stalled()
            }
            return Err(TIMEOUT);
        }
        w[41] = RSC_STA.load(Relaxed);
        Ok(())
    }
}
unsafe extern "C" fn execute(work: *mut b::work_struct) {
    unsafe {
        let job = kernel::container_of!(work, Job, work);
        let e = (*job).engine;
        (*job).result = errno(transition(|| {
            if FAILED.load(Acquire) {
                return Err(IO);
            }
            let stride = *STRIDE.get(e).ok_or(INVALID)?;
            let words = (*job).count.checked_mul(stride).ok_or(RANGE)?;
            for w in core::slice::from_raw_parts_mut((*job).frames, words).chunks_exact_mut(stride)
            {
                if e == ROLL {
                    run_rsc(w)?
                } else {
                    run_mfb(e, w)?
                }
            }
            Ok(())
        }));
        let s = &*(*job).signal;
        if (*job).result == 0 {
            s.fetch_add(1, Release);
        } else {
            s.fetch_or(1 << 31, Release);
        }
        notify()
    }
}
unsafe fn destroy(st: &mut Locked, j: *mut Job) {
    unsafe {
        (*j).pins.clear(st);
        free((*j).frames);
        free(j)
    }
}
unsafe fn enqueue(
    st: &mut Locked,
    q: *mut Queue,
    e: usize,
    count: usize,
    exec: u32,
    frames: *mut u32,
) -> Ret {
    unsafe {
        let Some((&depth, &stride)) = DEPTH.get(e).zip(STRIDE.get(e)) else {
            free(frames);
            return Err(INVALID);
        };
        let Some(slot) = (*q).cursor.tail(depth).and_then(|i| (*q).jobs.get_mut(i)) else {
            free(frames);
            return Err(AGAIN);
        };
        let Some(words) = count.checked_mul(stride) else {
            free(frames);
            return Err(RANGE);
        };
        let j = match alloc::<Job>(1) {
            Ok(j) => j,
            Err(e) => {
                free(frames);
                return Err(e);
            }
        };
        (*j).engine = e;
        (*j).frames = frames;
        (*j).count = count;
        (*j).exec = exec;
        (*j).signal = &raw const (*q).signal;
        for w in core::slice::from_raw_parts_mut(frames, words).chunks_exact_mut(stride) {
            let rc = if e == ROLL {
                validate_rsc(w, |fd, offset, base, len| {
                    let addr = if base == 0 {
                        (*j).pins.fd(st, fd, 9, offset, false)?
                    } else {
                        base
                    };
                    (*j).pins.span(st, addr, len)?;
                    Ok(addr)
                })
            } else {
                validate_mfb(e, w, |addr, len| (*j).pins.span(st, addr, len))
            };
            if let Err(e) = rc {
                destroy(st, j);
                return Err(e);
            }
        }
        b::init_work_with_key(
            j.cast(),
            Some(execute),
            false,
            c"chopin_image".as_ptr(),
            null_mut(),
        );
        if !b::queue_work_on(
            b::wq_misc_consts_WORK_CPU_UNBOUND as _,
            st.dip.worker,
            j.cast(),
        ) {
            destroy(st, j);
            return Err(BUSY);
        }
        *slot = j;
        (*q).cursor.commit();
        Ok(())
    }
}
unsafe fn discard(st: &mut Locked, q: *mut Queue, e: usize) {
    unsafe {
        if let Some(i) = (*q).cursor.front() {
            if let Some(slot) = (*q).jobs.get_mut(i) {
                let j = mem::replace(slot, null_mut());
                b::flush_work(j.cast());
                destroy(st, j);
            }
            (*q).cursor.pop(DEPTH[e]);
        }
    }
}
pub(crate) unsafe fn release(st: &mut Locked, c: *mut Client) {
    unsafe {
        for e in 0..3 {
            let q = &raw mut (*c).queue[e];
            while (*q).cursor.front().is_some() {
                discard(st, q, e)
            }
        }
        free((*c).staged)
    }
}
pub(crate) unsafe fn wait_irq(c: *mut Client, node: usize, nr: u32, arg: usize) -> Ret {
    unsafe {
        let mut w = words::<7>(arg)?;
        let e = if node == RSC {
            ROLL
        } else {
            (nr as usize).checked_sub(10).ok_or(INVALID)?
        };
        if w[1] != if e == MSF { 1 } else { 0 } || w[0] > 4 {
            return Err(INVALID);
        }
        let s = &(*c).queue.get(e).ok_or(INVALID)?.signal;
        if matches!(w[0], 1 | 3 | 4) {
            s.store(0, Release)
        }
        if w[0] == 3 {
            return Ok(());
        }
        let mut error = false;
        wait(w[3], || {
            let v = s.load(Acquire);
            if v & 0x80000000 != 0 {
                s.fetch_and(0x7fffffff, AcqRel);
                error = true;
                return true;
            }
            v != 0 && (w[0] != 2 || s.compare_exchange(v, v - 1, AcqRel, Acquire).is_ok())
        })?;
        if error {
            return Err(IO);
        }
        w[2] = 1;
        put(arg, &w)
    }
}
unsafe fn request(
    st: &mut Locked,
    q: *mut Queue,
    e: usize,
    submit: bool,
    size: usize,
    arg: usize,
) -> Ret {
    unsafe {
        let small = size <= 12;
        let mut w = [0u32; 6];
        copy_in(w.as_mut_ptr(), arg, size)?;
        let ptr = if small { w[1] as usize } else { wide(&w, 2) };
        let exec = if small { 2 } else { 4 };
        if submit {
            let n = w[0] as usize;
            if n == 0 || n > MAX[e] || (e != ROLL && w[exec] > 1) {
                return Err(INVALID);
            }
            let words = n.checked_mul(STRIDE[e]).ok_or(RANGE)?;
            let bytes = words.checked_mul(4).ok_or(RANGE)?;
            let frames = alloc::<u32>(words)?;
            if let Err(err) = copy_in(frames, ptr, bytes) {
                free(frames);
                return Err(err);
            }
            return enqueue(st, q, e, n, w[exec], frames);
        }
        let Some(i) = (*q).cursor.front() else {
            return put(arg, &0u32);
        };
        let j = *(*q).jobs.get(i).ok_or(INVALID)?;
        b::flush_work(j.cast());
        if (*j).result != 0 {
            let rc = (*j).result;
            discard(st, q, e);
            return Err(rc);
        }
        if w[0] != 0 && (w[0] as usize) < (*j).count {
            return Err(-28);
        }
        copy_out(
            ptr,
            (*j).frames,
            (*j).count
                .checked_mul(STRIDE[e])
                .and_then(|n| n.checked_mul(4))
                .ok_or(RANGE)?,
        )?;
        w[0] = (*j).count as u32;
        w[exec] = (*j).exec;
        copy_out(arg, w.as_ptr(), size)?;
        discard(st, q, e);
        Ok(())
    }
}
unsafe fn single(st: &mut Locked, c: *mut Client, q: *mut Queue, nr: u32, arg: usize) -> Ret {
    unsafe {
        match nr {
            7 => {
                let n = words::<1>(arg)?[0] as usize;
                if n == 0 || n > 6 {
                    return Err(INVALID);
                }
                let buf = alloc::<u32>(42 * n)?;
                free((*c).staged);
                (*c).staged = buf;
                (*c).expected = n;
                (*c).received = 0;
                Ok(())
            }
            8 => {
                if (*c).staged.is_null() || (*c).received >= (*c).expected {
                    return Err(INVALID);
                }
                copy_in(
                    (*c).staged.add((*c).received.checked_mul(42).ok_or(RANGE)?),
                    arg,
                    168,
                )?;
                (*c).received = (*c).received.checked_add(1).ok_or(RANGE)?;
                if (*c).received == (*c).expected {
                    let frames = mem::replace(&mut (*c).staged, null_mut());
                    enqueue(st, q, ROLL, (*c).expected, 0, frames)?
                }
                Ok(())
            }
            _ => {
                let Some(i) = (*q).cursor.front() else {
                    return if nr == 10 {
                        put(arg, &0u32)
                    } else {
                        Err(AGAIN)
                    };
                };
                let j = *(*q).jobs.get(i).ok_or(INVALID)?;
                b::flush_work(j.cast());
                if (*j).result != 0 {
                    let rc = (*j).result;
                    discard(st, q, ROLL);
                    return Err(rc);
                }
                if nr == 10 {
                    return put(arg, &((*j).count as u32));
                }
                copy_out(arg, (*j).frames, 168)?;
                (*j).count = (*j).count.checked_sub(1).ok_or(INVALID)?;
                if (*j).count == 0 {
                    discard(st, q, ROLL)
                } else {
                    ptr::copy(
                        (*j).frames.add(42),
                        (*j).frames,
                        (*j).count.checked_mul(42).ok_or(RANGE)?,
                    )
                }
                Ok(())
            }
        }
    }
}
pub(crate) unsafe fn ioctl(
    st: &mut Locked,
    c: *mut Client,
    _pins: &mut iova::Client,
    node: usize,
    nr: u32,
    size: usize,
    arg: usize,
) -> Ret {
    unsafe {
        if node == DIP {
            return match nr {
                0 => {
                    let id = words::<1>(arg)?[0];
                    transition(|| defaults(id))
                }
                1 | 2 => isp::registers(node, 0, nr == 2, size, arg),
                4 => {
                    DIP_STATUS.fetch_and(!words::<3>(arg)?[2], AcqRel);
                    Ok(())
                }
                5 => {
                    DEBUG.store(words::<1>(arg)?[0], Relaxed);
                    Ok(())
                }
                7 => vote(st, DIP, words::<1>(arg)?[0]),
                8 => {
                    let w = words::<6>(arg)?;
                    DIP_STATUS.fetch_or(w[3], Release);
                    notify();
                    Ok(())
                }
                12 => dump_buffer(st, size, arg),
                13 => put(arg, &DUMP_INFO.each_ref().map(|v| v.load(Acquire))),
                14 => {
                    let mut w = [0u32; 6];
                    copy_in(w.as_mut_ptr(), arg, size)?;
                    let (id, base) = (w[0], w[1]);
                    if w[2] == 0 && (size == 16 || w[3] == 0) {
                        return Err(FAULT);
                    }
                    if !matches!(id, 1 | 2) {
                        return Err(INVALID);
                    }
                    st.dip.region[id as usize - 1] = base;
                    Ok(())
                }
                // Despite its GET name, 4.14 copies the first error from user.
                15 => {
                    FIRST_ERROR.store(words::<1>(arg)?[0], Release);
                    Ok(())
                }
                _ => Err(NOTTY),
            };
        }
        let e = if node == RSC { ROLL } else { (nr & 1) as usize };
        let q = &raw mut (*c).queue[e];
        match (node, nr) {
            (MFB, 0 | 1) | (RSC, 0) => {
                while (*q).cursor.front().is_some() {
                    discard(st, q, e)
                }
                (*q).signal.store(0, Release);
                if e == ROLL {
                    transition(|| rsc_reset())
                } else {
                    Ok(())
                }
            }
            (MFB, 2..=5) | (RSC, 1 | 2) => {
                kmi::profile::lab_info!(
                    "ISP6s engine {} control {:#x} pending {}\n",
                    e,
                    bank(node, if node == RSC { 0 } else { e as u32 })?.read(0),
                    (*q).signal.load(Acquire)
                );
                Ok(())
            }
            (MFB, 6..=9) | (RSC, 3 | 4) => isp::registers(
                node,
                if e == ROLL { 0 } else { e as u32 },
                matches!(nr, 4 | 8 | 9),
                size,
                arg,
            ),
            (MFB, 12 | 13) | (RSC, 6) => {
                if words::<3>(arg)?[2] & 1 != 0 {
                    (*q).signal.store(0, Release)
                }
                Ok(())
            }
            (RSC, 7 | 8 | 10 | 11) => single(st, c, q, nr, arg),
            (MFB, 14..=17) | (RSC, 9 | 12) => {
                request(st, q, e, matches!(nr, 9 | 14 | 15), size, arg)
            }
            _ => Err(NOTTY),
        }
    }
}
