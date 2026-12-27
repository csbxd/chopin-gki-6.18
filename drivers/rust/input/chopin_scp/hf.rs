// SPDX-License-Identifier: GPL-2.0-only
//! Android MediaTek HF manager. One subscription table and queue per open.
use super::*;
use core::sync::atomic::{AtomicBool, Ordering};
use kmi::misc::{Misc, Operations};
use wire::{
    cal_size, continuous, le64, physical, put, types, Request, COMMAND, DEPTH, EVENT, PACKET, RAW,
};

const EFAULT: i32 = -(b::EFAULT as i32);
const INPUT: u32 = b::POLLIN | b::POLLRDNORM;
pub(super) struct Client {
    // The kernel can traverse wait entries concurrently with any file op.
    // Never borrow this entire allocation once the queue is initialized.
    wait: b::wait_queue_head_t,
    requests: [Request; 32],
    ring: wire::Ring,
}
impl State {
    pub(super) fn users(&self) -> u32 {
        self.clients.iter().filter(|p| !p.is_null()).count() as u32
    }
    fn clients(&self) -> impl Iterator<Item = *mut Client> + '_ {
        self.clients.iter().copied().filter(|p| !p.is_null())
    }
    pub(super) fn detach(&mut self) {
        for p in self.clients() {
            unsafe {
                b::__wake_up(
                    &raw mut (*p).wait,
                    b::TASK_INTERRUPTIBLE,
                    0,
                    b::POLLHUP as *mut c_void,
                );
            }
        }
        self.clients.fill(null_mut());
    }
    fn retry(&mut self) {
        if self.reset {
            return;
        }
        self.hf.retries = 0;
        if !self.hf.suspended {
            scp_schedule(1000);
        }
    }
}

impl State {
    pub(super) fn discover(&mut self) -> Res {
        for ty in types().filter(|&ty| physical(ty)) {
            let ret = self.query(ty - 1, 5, 12);
            // A firmware NACK leaves an optional identity absent. A
            // transport failure is fatal except for the virtual prox.
            if ty != 8 && ret != Err(EREMOTEIO) {
                ret?;
            }
        }
        self.hf.discover().map_err(|e| e.to_errno())
    }
    pub(super) fn drain(&mut self, p: &[u8; 112], len: usize) {
        let mut rp = self.fifo.read(0);
        let wp = self.fifo.read(4);
        let size = self.fifo.read(8);
        let h = &mut self.hf;
        let Some(wp) = h.producer(p, len, rp, wp, size) else {
            return;
        };
        if rp == wp {
            return;
        }
        // readl() orders the producer pointer before the payload reads.
        let last = if wp == 0 { size } else { wp };
        let base = self.fifo.at(wire::HEADER as usize);
        h.clock(
            p,
            len,
            base.at(last.wrapping_sub(wire::RECORD) as usize).stamp(),
            unsafe { scp_boottime() } as i64,
            unsafe { scp_counter() },
        );
        for _ in 0..(DEPTH * 4) {
            if rp == wp {
                break;
            }
            self.hf.records = self.hf.records.wrapping_add(1);
            self.dispatch(base.at(rp as usize));
            rp = wire::next_record(rp);
        }
        if rp != wp {
            let lost = wp.wrapping_add(wire::FIFO).wrapping_sub(rp) % wire::FIFO / wire::RECORD;
            self.hf.dropped = self.hf.dropped.saturating_add(lost);
        }
        self.fifo.write(0, wp);
    }

    fn dispatch(&mut self, rec: Io) {
        let h = &mut self.hf;
        let Some((i, event)) = h.event(|off| rec.read(off), unsafe { scp_boottime() } as i64)
        else {
            return;
        };
        if wire::wakeup_event(&event) {
            scp_wakeup(self.dev, 250);
        }
        for &client in &self.clients {
            if client.is_null() {
                continue;
            }
            // LOCK prevents release, subscription changes and concurrent reads.
            unsafe {
                let r = &mut (*client).requests[i & 31];
                if !h.enqueue(r, &mut (*client).ring, &event) {
                    continue;
                }
                b::__wake_up(
                    &raw mut (*client).wait,
                    b::TASK_INTERRUPTIBLE,
                    1,
                    INPUT as *mut c_void,
                );
            }
        }
    }

    fn apply(&mut self, i: usize, ty: u8) -> Res {
        let i = i & 31;
        self.hf.power(self.hf.suspended, scp_panel_state());
        let (rate, latency) = self.hf.demand(
            ty,
            self.clients()
                .map(|client| unsafe { (*client).requests[i] }),
        );
        let st = &self.hf.streams[i];
        if self.hf.dirty & (1 << i) == 0 && st.rate == rate && st.latency == latency {
            return Ok(());
        }
        let old = st.rate;
        self.hf.dirty |= 1 << i;
        let target = self.hf.freq_with(Some((i, rate, latency)));
        if target == 280 && rate != 0 {
            self.update_freq(target)?;
        }
        self.command(
            ty,
            (rate != 0) as u8,
            if rate == 0 { old } else { rate },
            latency,
            &[],
        )?;
        self.hf.streams[i].rate = rate;
        self.hf.streams[i].latency = latency;
        self.hf.dirty &= !(1 << i);
        // Suspend checks the clock once after batching all active streams.
        if target == 196 && !self.hf.suspended && self.update_freq(target).is_err() {
            self.retry();
        }
        if old == 0 && rate != 0 {
            scp_schedule(0);
        }
        Ok(())
    }
    fn apply_raw(&mut self, i: usize, ty: u8) -> Res {
        let i = i & 31;
        let raw = self
            .clients()
            .any(|p| unsafe { (*p).requests[i].want & RAW != 0 });
        if self.hf.raw_dirty & (1 << i) == 0 && self.hf.streams[i].raw == raw {
            return Ok(());
        }
        self.hf.raw_dirty |= 1 << i;
        self.transaction(|s| s.query(ty.wrapping_sub(1), 10, raw as u32))?;
        self.hf.streams[i].raw = raw;
        self.hf.raw_dirty &= !(1 << i);
        if raw {
            scp_schedule(0);
        }
        Ok(())
    }
    pub(super) fn elliptic(&mut self, enable: bool) -> Res {
        if !self.started || self.reset {
            return Err(EAGAIN);
        }
        let i = self.hf.slot(89).map_err(|_| ENODEV)?;
        let old = self.hf.elliptic;
        self.hf.elliptic = if enable {
            old.checked_add(1).ok_or(EBUSY)?
        } else {
            old.saturating_sub(1)
        };
        let ret = self.apply(i, 89);
        if ret.is_err() {
            self.hf.elliptic = old;
            self.retry();
        }
        ret
    }
    fn reconcile(&mut self) {
        if self.hf.suspended {
            return;
        }
        if self.reset && self.start().is_err() {
            return;
        }
        if !self.started {
            return;
        }
        let continuous_active = types()
            .enumerate()
            .any(|(i, ty)| continuous(ty) && self.hf.streams[i & 31].rate != 0);
        self.hf.power(false, scp_panel_state());
        if self.hf.needs_unmask() {
            let _ = self.mask(false);
        }
        if expired(self.hf.next_sync) {
            let _ = self.transaction(|s| s.query(0, 8, 0));
            self.hf.next_sync = deadline(10000);
        }
        for (i, ty) in types().enumerate() {
            if self.reset {
                return;
            }
            if self.hf.present & (1 << i) == 0 {
                continue;
            }
            let st = &self.hf.streams[i & 31];
            if self.hf.cal_dirty & (1 << i) != 0 {
                let cal = st.cal;
                if let Some(data) = cal.get(..st.cal_len) {
                    if self.command(ty, 3, 0, 0, data).is_ok() {
                        self.hf.cal_dirty &= !(1 << i);
                    }
                }
            }
            if self.hf.streams[i & 31].rate != 0 || self.hf.dirty & (1 << i) != 0 {
                let _ = self.apply(i, ty);
            }
            if self.hf.raw_dirty & (1 << i) != 0 {
                let _ = self.apply_raw(i, ty);
            }
        }
        if self.reset {
            return;
        }
        let freq_ok = self.update_freq(self.hf.target_freq()).is_ok();
        if self.reset {
            // request_reset already scheduled recovery with its own budget.
            return;
        }
        let h = &mut self.hf;
        if freq_ok && h.dirty | h.raw_dirty | h.cal_dirty == 0 && !h.mask_dirty {
            h.retries = 0;
            if h.streams.iter().any(|st| st.rate != 0 || st.raw) {
                scp_schedule(if continuous_active { 1000 } else { 10000 });
            }
        } else if let Some(delay) = h.retry_delay() {
            scp_schedule(delay);
        }
    }

    // Do not retain a reference to a client across an IPI transaction:
    // receive() may dispatch events synchronously, even a flush completion.
    unsafe fn control(&mut self, p: *mut Client, cmd: &[u8; COMMAND]) -> Res {
        unsafe {
            if !self.clients.contains(&p) {
                return Err(ENODEV);
            }
            let ty = cmd[0];
            let i = self.hf.slot(ty).map_err(|_| ENODEV)? & 31;
            let len = cmd[2] as usize;
            if len > 48 {
                return Err(EINVAL);
            }
            let old = (*p).requests[i];
            let rate = self.hf.streams[i].rate;
            match cmd[1] {
                0 | 1 => {
                    let (rate, latency) = if cmd[1] == 0 {
                        (0, 0)
                    } else {
                        wire::batch(ty, le64(&cmd[4..]) as i64, le64(&cmd[12..]) as i64)
                    };
                    if old.rate == 0 && rate != 0 {
                        (*p).requests[i].start_time = scp_boottime() as i64;
                    }
                    (*p).requests[i].rate = rate;
                    (*p).requests[i].latency = latency;
                    let ret = self.apply(i, ty);
                    if ret.is_err() {
                        self.hf
                            .failed_request(i, &mut (*p).requests[i], old, cmd[1] == 1);
                        self.retry();
                    } else if rate == 0 {
                        (*p).requests[i].start_time = 0;
                        (*p).requests[i].stamp = 0;
                    }
                    ret
                }
                2 => {
                    if old.rate == 0 {
                        return Err(EINVAL);
                    }
                    (*p).requests[i].flush = old.flush.checked_add(1).ok_or(EINVAL)?;
                    let ret = self.command(ty, 2, rate, 0, &[]);
                    if ret.is_err() {
                        (*p).requests[i].flush = (*p).requests[i].flush.saturating_sub(1);
                    }
                    ret
                }
                3 | 5 => self.command(ty, if cmd[1] == 3 { 4 } else { 5 }, rate, 0, &[]),
                4 => {
                    if len == 0 || cal_size(ty) == 0 {
                        return Err(EINVAL);
                    }
                    let data = cmd[4..].get(..len).ok_or(EINVAL)?;
                    self.command(ty, 3, 0, 0, data)?;
                    let st = &mut self.hf.streams[i];
                    st.cal.fill(0);
                    put(&mut st.cal, data);
                    st.cal_len = len;
                    self.hf.cal_dirty &= !(1 << i);
                    Ok(())
                }
                6 => {
                    if cmd[4] != 0 {
                        (*p).requests[i].want |= RAW;
                    } else {
                        (*p).requests[i].want &= !RAW;
                    }
                    let ret = self.apply_raw(i, ty);
                    if ret.is_err() {
                        (*p).requests[i].want = old.want;
                        self.retry();
                    }
                    ret
                }
                _ => Err(-(b::EOPNOTSUPP as i32)),
            }
        }
    }
}

#[no_mangle]
pub(super) extern "C" fn scp_reconcile(_: *mut b::work_struct) {
    let _ = with_state(|s| {
        // Cover the full replay of subscriptions as well as the boot wait.
        RECOVERING.store(s.reset, Ordering::Release);
        s.reconcile();
        RECOVERING.store(false, Ordering::Release);
        Ok(())
    });
}

#[no_mangle]
pub(super) extern "C" fn scp_pm(_: *mut b::notifier_block, event: usize, _: *mut c_void) -> i32 {
    if !matches!(event, 3 | 4) {
        return 0;
    }
    with_state(|s| {
        if !s.sensors {
            return Ok(0);
        }
        let suspend = event == 3;
        s.hf.power(suspend, scp_panel_state());
        let resetting = s.reset;
        if suspend && s.started && !s.reset {
            for (i, ty) in types().enumerate() {
                if continuous(ty) && s.hf.streams[i & 31].rate != 0 {
                    let _ = s.apply(i, ty);
                }
            }
        }
        // A pending reset is not proof of a safe OPP. Until the cores are
        // parked, require a confirmed 196 MHz even on a second PREPARE.
        if suspend || (s.started && !s.reset) {
            let result = s.update_freq(s.hf.target_freq());
            if suspend && result.is_err() {
                s.hf.power(false, scp_panel_state());
                // A reset requested while suspended could not queue work.
                // Preserve the backoff of any recovery already in progress.
                if !resetting {
                    scp_schedule(0);
                }
                return Ok(0x8002); // NOTIFY_BAD
            }
        }
        if s.started && !s.reset {
            let _ = s.mask(suspend);
            if !suspend {
                // Keep the last offset until a new post-resume notification.
                let _ = s.transaction(|s| s.query(0, 8, 0));
                s.hf.next_sync = deadline(10000);
            }
        }
        if !suspend {
            s.hf.retries = 0;
            scp_schedule(0);
        }
        Ok(1)
    })
    .unwrap_or(0)
}

pub(super) static MISC: Misc = Misc::new();
static KEY: Storage<b::lock_class_key> = Storage::zeroed();
pub(super) unsafe fn init_ops(owner: *mut b::module) {
    unsafe {
        MISC.init_ops(
            owner,
            c"hf_manager",
            Operations {
                open: Some(open),
                release: Some(release),
                poll: Some(poll),
                read: Some(read),
                write: Some(write),
                ioctl: Some(ioctl),
                compat_ioctl: Some(b::compat_ptr_ioctl),
            },
        );
    }
}

// The worker holds LOCK while it polls READY. Sleeping unconditionally on
// that lock can block the camera HAL for the entire boot timeout. Retry
// ordinary contention (including a concurrent first open) as before.
static RECOVERING: AtomicBool = AtomicBool::new(false);

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn mutex_trylock(lock: *mut b::mutex) -> i32;
}

fn with_open_state(f: impl FnOnce(&mut State) -> Res) -> Res {
    let lock = LOCK.raw();
    // SAFETY: the same mutex as with_state protects ACTIVE and its devres.
    // Never return between successful acquisition and the matching unlock.
    unsafe {
        while mutex_trylock(lock) == 0 {
            if RECOVERING.load(Ordering::Acquire) {
                return Err(EAGAIN);
            }
            sleep(500, 1000);
        }
        let result = ACTIVE.ptr().read().as_mut().ok_or(ENODEV).and_then(f);
        b::mutex_unlock(lock);
        result
    }
}

unsafe extern "C" fn open(inode: *mut b::inode, file: *mut b::file) -> i32 {
    unsafe {
        errno(with_open_state(|s| {
            if s.reset {
                // Only the worker may reboot. New demand after exhausted
                // retries can rearm it without postponing pending work.
                if !s.hf.suspended {
                    platform::queue_recovery();
                }
                return Err(EAGAIN);
            }
            let slot = s.clients.iter().position(|p| p.is_null()).ok_or(EBUSY)?;
            s.start()?;
            check(b::nonseekable_open(inode, file))?;
            let dst = s.clients.get_mut(slot).ok_or(EBUSY)?;
            let p = checked(scp_alloc(size_of::<Client>()))?.cast::<Client>();
            b::__init_waitqueue_head(&raw mut (*p).wait, c"hf_manager".as_ptr(), KEY.ptr());
            *dst = p;
            (*file).private_data = p.cast();
            Ok(())
        }))
    }
}
unsafe extern "C" fn release(_: *mut b::inode, file: *mut b::file) -> i32 {
    unsafe {
        let p = (*file).private_data.cast::<Client>();
        let _ = with_state(|s| {
            let slot = s.clients.iter_mut().find(|v| **v == p).ok_or(ENODEV)?;
            *slot = null_mut();
            for (i, ty) in types().enumerate() {
                let old = (*p).requests[i & 31];
                if old.rate != 0 || s.hf.dirty & (1 << i) != 0 {
                    let _ = s.apply(i, ty);
                }
                if old.want & RAW != 0 {
                    let _ = s.apply_raw(i, ty);
                }
            }
            if s.hf.dirty | s.hf.raw_dirty != 0 {
                s.retry();
            }
            Ok(())
        });
        scp_free(p.cast(), size_of::<Client>());
        0
    }
}
unsafe extern "C" fn poll(file: *mut b::file, table: *mut b::poll_table_struct) -> b::__poll_t {
    unsafe {
        let p = (*file).private_data.cast::<Client>();
        b::poll_wait(file, &raw mut (*p).wait, table);
        with_state(|s| {
            if !s.clients.contains(&p) {
                return Err(ENODEV);
            }
            Ok(if (*p).ring.empty() { 0 } else { INPUT })
        })
        .unwrap_or(b::POLLHUP) as _
    }
}
unsafe extern "C" fn read(
    file: *mut b::file,
    out: *mut c_char,
    n: usize,
    _: *mut b::loff_t,
) -> isize {
    unsafe {
        let p = (*file).private_data.cast::<Client>();
        if n != 0 && n < EVENT {
            return EINVAL as isize;
        }
        let mut copied = 0usize;
        for _ in 0..(n / EVENT).min(DEPTH) {
            let Some(event) = LOCK.with(|| (*p).ring.pop()) else {
                break;
            };
            if b::copy_to_user(
                out.wrapping_add(copied).cast(),
                event.as_ptr().cast(),
                EVENT,
            ) != 0
            {
                if copied == 0 {
                    return EFAULT as isize;
                }
                break;
            }
            copied = copied.wrapping_add(EVENT);
        }
        copied as isize
    }
}
unsafe extern "C" fn write(
    file: *mut b::file,
    input: *const c_char,
    n: usize,
    _: *mut b::loff_t,
) -> isize {
    unsafe {
        if n != COMMAND {
            return EINVAL as isize;
        }
        let mut cmd = [0; COMMAND];
        if b::copy_from_user(cmd.as_mut_ptr().cast(), input.cast(), COMMAND) != 0 {
            return EFAULT as isize;
        }
        // The Android HAL expects zero on a successful control operation.
        errno(with_state(|s| s.control((*file).private_data.cast(), &cmd))) as isize
    }
}
unsafe extern "C" fn ioctl(file: *mut b::file, cmd: u32, arg: usize) -> isize {
    unsafe {
        let Some(nr) = wire::ioctl(cmd) else {
            return -(b::ENOTTY as isize);
        };
        let mut pkt = [0; PACKET];
        if b::copy_from_user(pkt.as_mut_ptr().cast(), arg as _, PACKET) != 0 {
            return EFAULT as isize;
        }
        let p = (*file).private_data.cast::<Client>();
        let result = with_state(|s| {
            if !s.clients.contains(&p) {
                return Err(ENODEV);
            }
            s.hf.ioctl(
                nr,
                &mut pkt,
                &mut (*p).requests,
                s.started && !s.reset,
                &mut s.als,
                || b::wmb(),
            )?;
            Ok(())
        });
        if let Err(e) = result {
            return e as isize;
        }
        if !(2..=5).contains(&nr) && b::copy_to_user(arg as _, pkt.as_ptr().cast(), PACKET) != 0 {
            return EFAULT as isize;
        }
        0
    }
}
