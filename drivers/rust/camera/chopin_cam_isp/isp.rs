// SPDX-License-Identifier: GPL-2.0-only
//! CAM_A/B/C and CAMSV0..7. The paired DT's IRQ 11 belongs to the CCU.
use super::*;
use core::sync::atomic::AtomicU64;

struct Line {
    reg: Reg,
    irq: u32,
    sv: bool,
    status: [[AtomicU32; 32]; 2],
    errors: [AtomicU32; 4],
    sof: AtomicU32,
    vsync: AtomicU32,
    done: AtomicU32,
    drops: AtomicU32,
    timestamp: AtomicU64,
}
static LINES: Storage<[Line; 11]> = Storage::zeroed();
static BANKS: Storage<[[Reg; 18]; 4]> = Storage::zeroed();
static COUNT: AtomicU32 = AtomicU32::new(1);
static DEBUG: AtomicU32 = AtomicU32::new(0);
pub(super) struct State {
    keys: [[u8; 32]; 32],
    active: [u32; 11],
    virtual_channels: [u32; 3],
    note: [u32; 11],
    raw_base: [u32; 3],
    raw_pins: iova::Pins,
    qos: [[u32; 65]; 2],
}
const IRQ_FLAGS: usize = 0x90004;
pub(crate) unsafe fn bank(node: usize, id: u32) -> Ret<Reg> {
    unsafe {
        (*BANKS.ptr())
            .get(node)
            .and_then(|row| row.get(id as usize))
            .copied()
            .filter(|r| !r.0.is_null())
            .ok_or(INVALID)
    }
}
unsafe fn line(id: u32) -> Ret<&'static Line> {
    unsafe { (*LINES.ptr()).get(id as usize).ok_or(INVALID) }
}
unsafe extern "C" fn irq(_: i32, data: *mut c_void) -> b::irqreturn {
    unsafe {
        let l = &*data.cast::<Line>();
        let sig = l.reg.read(if l.sv { 0x1c } else { 0x104 });
        let dma = if l.sv {
            0
        } else {
            let dma = l.reg.read(0x114);
            l.reg.read(0x154);
            for (i, off) in [0x124, 0x134, 0x144].into_iter().enumerate() {
                l.errors[i + 1].fetch_or(l.reg.read(off), Relaxed);
            }
            if sig & 0x10000 != 0 {
                l.done.fetch_add(1, Relaxed);
            }
            if sig & 0x800000 != 0 {
                l.drops.fetch_add(1, Relaxed);
            }
            dma
        };
        let bits = sig & if l.sv { 0x184f } else { 0x1404f };
        l.errors[0].fetch_or(sig & !bits, Relaxed);
        if bits & 1 != 0 {
            l.vsync.fetch_add(1, Relaxed);
        }
        if bits & 64 != 0 {
            let _ = l
                .timestamp
                .compare_exchange(0, ktime_get_mono_fast_ns(), Release, Relaxed);
            l.sof.fetch_add(1, Relaxed);
        }
        if bits | dma != 0 {
            for key in 0..32 {
                l.status[0][key].fetch_or(bits, Release);
                l.status[1][key].fetch_or(dma, Release);
            }
            notify();
        }
        b::irqreturn::IRQ_HANDLED
    }
}
pub(crate) unsafe fn setup(pd: *mut b::platform_device) -> Ret {
    unsafe {
        let dev = &raw mut (*pd).dev;
        for node in 0..4 {
            for id in 0..18 {
                if let Some((base, size)) = window(node, id) {
                    (*BANKS.ptr())[node][id as usize] = Reg::map(dev, base, size)?;
                }
            }
        }
        for id in 0..11 {
            let l = &raw mut (*LINES.ptr())[id];
            (*l).sv = id >= 3;
            (*l).reg = bank(ISP, 7 + id as u32)?;
            let n = b::platform_get_irq(pd, id as _);
            check(n)?;
            (*l).irq = n as u32;
            check(kmi::irq::devm_request_irq(
                dev,
                n as _,
                Some(irq),
                IRQ_FLAGS,
                c"isp6s".as_ptr(),
                l.cast(),
            ))?;
        }
        Ok(())
    }
}
fn clear(l: &Line) {
    for row in &l.status {
        for s in row {
            s.store(0, Release)
        }
    }
    l.sof.store(0, Relaxed);
    l.timestamp.store(0, Release);
}
pub(crate) unsafe fn start() {
    unsafe {
        COUNT.store(1, Release);
        for l in &*LINES.ptr() {
            clear(l);
            l.done.store(0, Relaxed);
            l.drops.store(0, Relaxed);
            l.vsync.store(0, Relaxed);
            for e in &l.errors {
                e.store(0, Relaxed)
            }
            b::enable_irq(l.irq);
        }
    }
}
pub(crate) unsafe fn stop(st: &mut Locked) {
    unsafe {
        for l in &*LINES.ptr() {
            b::disable_irq(l.irq);
            let tg = if l.sv { 0x130 } else { 0x1f00 };
            if (l.reg.read(tg) | l.reg.read(tg + 4)) & 1 != 0
                || if l.sv {
                    l.reg.read(0x10) & 16 != 0
                } else {
                    l.reg.read(0x14) | l.reg.read(0x18) != 0
                }
            {
                if reset(l).is_err() {
                    dma_stalled()
                }
            }
        }
        st.isp.active = [0; 11];
        st.isp.virtual_channels = [0; 3];
        st.isp.raw_base = [0; 3];
        mem::take(&mut st.isp.raw_pins).clear(st);
    }
}
fn reset(l: &Line) -> Ret {
    reset_source(&l.reg, l.sv)
}
unsafe fn pending(id: u32, key: u32, kind: u32) -> Ret<&'static AtomicU32> {
    unsafe {
        if key >= 32 || kind > 1 {
            return Err(INVALID);
        }
        Ok(&line(id)?.status[kind as usize][key as usize])
    }
}
pub(crate) fn consume(s: &AtomicU32, mask: u32, mode: u32, ms: u32) -> Ret {
    if mask == 0 || mode > 3 {
        return Err(INVALID);
    }
    if mode == 1 || mode == 2 {
        s.fetch_and(!mask, AcqRel);
    }
    if mode == 2 {
        return Ok(());
    }
    if mode == 3 {
        s.store(0, Release)
    }
    wait(ms, || s.fetch_and(!mask, AcqRel) & mask != 0)
}
pub(crate) unsafe fn wait_irq(arg: usize) -> Ret {
    unsafe {
        let w = words::<14>(arg)?;
        let key = if w[5] < 32 { w[5] } else { 0 };
        let kind = if w[3] < 2 { w[3] } else { 0 };
        consume(pending(w[0], key, kind)?, w[4], w[2], w[6])
    }
}
unsafe fn register(st: &mut Locked, arg: usize) -> Ret {
    unsafe {
        let mut name = [0u8; 32];
        copy_in(name.as_mut_ptr(), arg.wrapping_add(4), 32)?;
        name[31] = 0;
        let n = name.iter().position(|x| *x == 0).unwrap_or(31);
        name[n..].fill(0);
        let count = COUNT.load(Acquire) as usize;
        let i = (1..count)
            .find(|&i| st.isp.keys.get(i) == Some(&name))
            .unwrap_or(count);
        if i >= 32 {
            return Err(-28);
        }
        put(arg, &(i as u32))?;
        if i == count {
            st.isp.keys[i] = name;
            COUNT.store(i as u32 + 1, Release)
        }
        Ok(())
    }
}

// All four register ioctls transfer {module, byte offset, value} triples.
pub(crate) unsafe fn registers(
    node: usize,
    engine: u32,
    write: bool,
    size: usize,
    arg: usize,
) -> Ret {
    unsafe {
        let (ptr, n) = if size == 8 {
            let w = words::<2>(arg)?;
            (w[0] as usize, w[1])
        } else {
            let w = words::<4>(arg)?;
            (wide(&w, 0), w[2])
        };
        for i in 0..n as usize {
            let data = ptr.checked_add(12 * i).ok_or(FAULT)?;
            let [module, off, v] = words::<3>(data)?;
            let id = if node >= MFB { engine } else { module };
            let (_, len) = window(node, id).ok_or(INVALID)?;
            if off & 3 != 0 || off as usize >= len {
                return Err(INVALID);
            }
            let r = bank(node, id)?;
            if write {
                r.write(off as usize, v)
            } else {
                put(data.wrapping_add(8), &r.read(off as usize))?
            }
        }
        Ok(())
    }
}

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn remap_pfn_range(
        v: *mut b::vm_area_struct,
        addr: usize,
        pfn: usize,
        len: usize,
        prot: usize,
    ) -> i32;
    fn ktime_get_boot_fast_ns() -> u64;
}
pub(crate) unsafe extern "C" fn mmap(file: *mut b::file, v: *mut b::vm_area_struct) -> i32 {
    unsafe {
        let node = (*(*file).private_data.cast::<File>()).node;
        let fields = v.cast::<abi::Vma>();
        let start = (*fields).start;
        let Some(size) = (*fields).end.checked_sub(start) else {
            return INVALID;
        };
        let pfn = (*fields).pgoff;
        let flags = (*fields).flags;
        if !mmap_window(node, pfn, size) {
            return if node == SENINF { INVALID } else { AGAIN };
        }
        if flags & 12 != 8 {
            return if node == SENINF { -13 } else { INVALID };
        }
        if node == SENINF {
            if let Err(e) = power::wait_seninf() {
                return e;
            }
        }
        // arm64 pgprot_noncached: MT_DEVICE_nGnRnE, PXN, UXN.
        let prot = ((*fields).prot & !0x1c) | (3 << 2) | (3 << 53);
        (*fields).prot = prot;
        (*fields).flags = (flags & !0x40) | 0x4044000;
        remap_pfn_range(v, start, pfn, size, prot)
    }
}
unsafe fn global_time(arg: usize) -> Ret {
    unsafe {
        let ticks = wide(&words::<4>(arg)?, 0) as u64;
        let now: u64;
        let freq: u64;
        core::arch::asm!("mrs {},cntvct_el0","mrs {},cntfrq_el0",out(reg)now,out(reg)freq,options(nostack));
        if freq == 0 {
            return Err(IO);
        }
        let d = now.abs_diff(ticks);
        let ns = (d / freq)
            .saturating_mul(1_000_000_000)
            .saturating_add((d % freq).saturating_mul(1_000_000_000) / freq);
        let convert = |t: u64| {
            if now >= ticks {
                t.saturating_sub(ns) / 1000
            } else {
                t.saturating_add(ns) / 1000
            }
        };
        put(
            arg,
            &[
                convert(ktime_get_mono_fast_ns()),
                convert(ktime_get_boot_fast_ns()),
            ],
        )
    }
}
unsafe fn patch_raw(st: &mut Locked, size: usize, arg: usize) -> Ret {
    unsafe {
        let mut w = [0u32; 4];
        copy_in(w.as_mut_ptr(), arg, size)?;
        let [id, master, slaves, twin] = w[0].to_le_bytes();
        if id >= 3 {
            return Err(FAULT);
        }
        let addr = if size == 8 { w[1] } else { w[2] };
        if addr != 0 {
            let mut pins = mem::take(&mut st.isp.raw_pins);
            let rc = pins.span(st, addr, 16);
            st.isp.raw_pins = pins;
            rc?;
        }
        let bases = &mut st.isp.raw_base;
        bases[id as usize] = addr;
        if let Some(order) = raw_order(master, slaves, twin) {
            if order.iter().all(|&i| bases.get(i).is_some_and(|&v| v != 0)) {
                let primary = *order.last().ok_or(INVALID)?;
                bank(ISP, 7u32.checked_add(primary as u32).ok_or(RANGE)?)?.write(0x58, 0x10000);
                for &i in order {
                    let base = bases.get_mut(i).ok_or(INVALID)?;
                    bank(ISP, 7u32.checked_add(i as u32).ok_or(RANGE)?)?.write(0x214, *base);
                    *base = 0;
                }
            }
        }
        Ok(())
    }
}
unsafe fn buffer(st: &mut Locked, size: usize, arg: usize) -> Ret {
    unsafe {
        let [action, id, stream] = words::<3>(arg)?;
        let l = line(id)?;
        if stream >= 32 {
            return Err(INVALID);
        }
        let mask = &mut st.isp.active[id as usize];
        match action {
            0 => {
                let ptr = if size == 24 {
                    words::<6>(arg)?[5] as usize
                } else {
                    wide(&words::<10>(arg)?, 8)
                };
                let mut flags = [0u8; 32];
                copy_in(flags.as_mut_ptr(), ptr, 32)?;
                *mask = flags
                    .iter()
                    .enumerate()
                    .fold(0, |m, (i, x)| m | ((*x != 0) as u32).wrapping_shl(i as u32));
            }
            1 => {
                *mask &= !(1 << stream);
                if *mask & if l.sv { 1 } else { 5 } == 0 {
                    clear(l)
                }
            }
            _ => return Err(INVALID),
        }
        Ok(())
    }
}
pub(crate) unsafe fn ioctl(
    st: &mut Locked,
    c: &mut iova::Client,
    nr: u32,
    size: usize,
    arg: usize,
) -> Ret {
    unsafe {
        let word = || words::<1>(arg).map(|w| w[0]);
        match nr {
            0 => reset(line(word()?.checked_sub(7).ok_or(INVALID)?)?),
            1 | 2 => registers(ISP, 0, nr == 2, size, arg),
            4 => {
                let [id, key, kind, mask] = words::<4>(arg)?;
                pending(id, key, kind)?.fetch_and(!mask, AcqRel);
                Ok(())
            }
            5 => buffer(st, size, arg),
            7 => {
                DEBUG.store(word()?, Relaxed);
                Ok(())
            }
            9 | 12 | 25 | 43 => {
                let l = line(word()?)?;
                let s = match nr {
                    9 => &l.sof,
                    12 => &l.drops,
                    25 => &l.vsync,
                    _ => &l.done,
                };
                put(arg, &s.load(Acquire))
            }
            10 => {
                let l = line(word()?)?;
                let mut errors = [0u32; 32];
                if !l.sv {
                    for (idx, off) in [
                        0x4068, 0x406c, 0x4070, 0x4074, 0x4078, 0x407c, 0x4080, 0x4040, 0x4048,
                        0x4044, 0x404c, 0x4028, 0x4050, 0x4058, 0x405c, 0x4054, 0x4064, 0x4060,
                        0x4094, 0x4084, 0x4088, 0x408c, 0x4020, 0x4038, 0x402c, 0x403c, 0x4024,
                        0x4030, 0x5020, 0x4034,
                    ]
                    .into_iter()
                    .enumerate()
                    {
                        errors[idx] = l.reg.read(off);
                    }
                }
                put(arg, &errors)
            }
            11 => {
                for (i, l) in (*LINES.ptr()).iter().enumerate() {
                    let row = l.errors.each_ref().map(|e| e.swap(0, AcqRel));
                    put(arg.wrapping_add(16 * i), &row)?;
                }
                Ok(())
            }
            13 => vote(st, ISP, word()?),
            14 => register(st, arg),
            17 => {
                let w = words::<14>(arg)?;
                if w[4] == 0 {
                    return Err(INVALID);
                }
                pending(w[0], w[5], w[3])?.fetch_or(w[4], Release);
                notify();
                Ok(())
            }
            18 => {
                let t = line(word()?)?.timestamp.load(Acquire);
                put(
                    arg,
                    &[(t / 1000000000) as u32, ((t / 1000) % 1000000) as u32],
                )
            }
            19 => word().map(|_| ()),
            20 | 39 => {
                if word()? != power::isp_level_mhz()? {
                    return Err(RANGE);
                }
                Ok(())
            }
            21 | 41 => {
                let mut rates = [0u32; 11];
                rates[0] = 1;
                rates[1] = power::isp_level_mhz()?;
                put(arg, &rates)
            }
            22 | 40 => put(arg, &[power::isp_level_mhz()?; 2]),
            23 => global_time(arg),
            24 => {
                let [on, id] = words::<2>(arg)?;
                let l = line(id.checked_sub(7).ok_or(INVALID)?)?;
                if (l.sv && !matches!(on, 10 | 11)) || (!l.sv && on > 1) {
                    return Err(INVALID);
                }
                let off = if l.sv { 0x134 } else { 0x1f04 };
                let old = l.reg.read(off);
                if on & 1 != 0 && old & 1 == 0 {
                    l.timestamp.store(0, Release);
                }
                l.reg.write(off, (old & !1) | (on & 1));
                if l.reg.read(off) & 1 != on & 1 {
                    return Err(IO);
                }
                if on == 0 && old & 1 != 0 {
                    l.reg.poll(off + 0x38, 0x3e00, 0, 256000)?
                }
                Ok(())
            }
            26 => {
                for l in &*LINES.ptr() {
                    l.vsync.store(0, Release)
                }
                Ok(())
            }
            27 | 28 | 30 | 45..=48 => iova::isp_pin(st, c, nr, arg),
            29 => patch_raw(st, size, arg),
            35..=38 => copy_in(
                st.isp.qos[((nr - 35) % 2) as usize].as_mut_ptr(),
                arg,
                size.max(8),
            ),
            44 => {
                let note = words::<11>(arg)?;
                if note[9] > 3 {
                    return Err(INVALID);
                }
                for row in note[..9].chunks_exact(3) {
                    if row[1] | row[2] != 0
                        && (!(7..=9).contains(&row[0])
                            || row[1..].iter().any(|&v| v != 0 && !iova::span(st, v, 1)))
                    {
                        return Err(RANGE);
                    }
                }
                st.isp.note = note;
                Ok(())
            }
            49 => {
                let [id, n] = words::<2>(arg)?;
                if id >= 3 {
                    return Err(INVALID);
                }
                st.isp.virtual_channels[id as usize] = n;
                Ok(())
            }
            _ => Err(NOTTY),
        }
    }
}
