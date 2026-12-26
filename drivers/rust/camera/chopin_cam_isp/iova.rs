// SPDX-License-Identifier: GPL-2.0-only
//! /dev/ion compatibility on system DMA heaps. The two M4Us have distinct
//! endpoints; never infer an IOVA from a user address or an SG physical page.
#![allow(improper_ctypes)]
use super::*;

const PORTS: [&CStr; 13] = [
    c"xiaomi,k10a-camera-port416",
    c"xiaomi,k10a-camera-raw-a",
    c"xiaomi,k10a-camera-raw-c",
    c"xiaomi,k10a-camera-raw-b",
    c"xiaomi,k10a-camera-camsv",
    c"xiaomi,k10a-camera-dip-a",
    c"xiaomi,k10a-camera-dip-b",
    c"xiaomi,k10a-ccu-ctrl",
    c"xiaomi,k10a-ccu-ddr",
    c"xiaomi,k10a-camera-ipe-rsc",
    c"xiaomi,k10a-camera-mdp-even",
    c"xiaomi,k10a-camera-mdp-odd",
    c"",
];
static MATCHES: p::Matches<13> = p::Matches::new(PORTS);
static DRIVER: Storage<b::platform_driver> = Storage::zeroed();
// Prefixes and scatterlist stride from the GKI BTF.
#[repr(C)]
struct Buf {
    size: usize,
    file: *mut b::file,
    _tail: [u8; 240],
}
#[repr(C)]
struct Sg {
    link: usize,
    offset: u32,
    length: u32,
    dma: u64,
    len: u32,
    flags: u32,
}
#[repr(C)]
struct Table {
    list: *mut Sg,
    nents: u32,
    orig: u32,
}
const _: () = assert!(size_of::<Sg>() == 32);
#[repr(C)]
struct Domain {
    kind: u32,
    _pad: [u32; 9],
    first: u64,
    last: u64,
    forced: u8,
    _tail: [u8; 79],
}
const _: () = {
    assert!(size_of::<Buf>() == 256 && mem::offset_of!(Buf, file) == 8);
    assert!(size_of::<Table>() == 16 && mem::offset_of!(Table, nents) == 8);
    assert!(mem::offset_of!(Sg, dma) == 16 && mem::offset_of!(Sg, len) == 24);
    assert!(size_of::<Domain>() == 136 && mem::offset_of!(Domain, forced) == 56);
};
const _: () = assert!(mem::offset_of!(Domain, first) == 40);
unsafe extern "C" {
    fn dma_heap_find(name: *const c_char) -> *mut c_void;
    fn dma_heap_put(h: *mut c_void);
    fn dma_heap_buffer_alloc(h: *mut c_void, len: usize, fd_flags: u32, flags: u64) -> *mut Buf;
    fn dma_buf_get(fd: i32) -> *mut Buf;
    fn dma_buf_put(buf: *mut Buf);
    fn dma_buf_attach(buf: *mut Buf, dev: *mut b::device) -> *mut c_void;
    fn dma_buf_detach(buf: *mut Buf, a: *mut c_void);
    fn dma_buf_map_attachment_unlocked(a: *mut c_void, dir: i32) -> *mut Table;
    fn dma_buf_unmap_attachment_unlocked(a: *mut c_void, t: *mut Table, dir: i32);
    fn dma_buf_begin_cpu_access(buf: *mut Buf, dir: i32) -> i32;
    fn dma_buf_end_cpu_access(buf: *mut Buf, dir: i32) -> i32;
    fn get_file_active(f: *mut *mut b::file) -> *mut b::file;
    fn get_unused_fd_flags(flags: u32) -> i32;
    fn put_unused_fd(fd: u32);
    fn fd_install(fd: u32, f: *mut b::file);
    fn iommu_get_domain_for_dev(dev: *mut b::device) -> *mut Domain;
    fn dma_set_mask(dev: *mut b::device, mask: u64) -> i32;
    fn dma_set_coherent_mask(dev: *mut b::device, mask: u64) -> i32;
    fn devm_pm_runtime_enable(dev: *mut b::device) -> i32;
    fn __pm_runtime_resume(dev: *mut b::device, flags: i32) -> i32;
    fn __pm_runtime_suspend(dev: *mut b::device, flags: i32) -> i32;
}
unsafe extern "C" fn probe(pd: *mut b::platform_device) -> i32 {
    unsafe {
        let dev = &raw mut (*pd).dev;
        if (*dev).parent != *DEV.ptr() || iommu_get_domain_for_dev(dev).is_null() {
            return NO_DEV;
        }
        let mask = (1 << 34) - 1;
        let mut rc = dma_set_mask(dev, mask);
        if rc == 0 {
            rc = dma_set_coherent_mask(dev, mask)
        }
        if rc == 0 {
            let parms = (*dev.cast::<abi::Device>()).dma_parms;
            if !parms.is_null() {
                (*parms).max_segment_size = 64 << 20;
            }
            rc = devm_pm_runtime_enable(dev)
        }
        rc
    }
}
pub(crate) unsafe fn register(owner: *mut b::module) -> Ret {
    unsafe {
        FreezableWork::init(REAP.ptr(), reap);
        let d = &mut *DRIVER.ptr();
        d.driver.name = c"chopin-cam-dma".as_ptr();
        d.driver.of_match_table = MATCHES.as_ptr();
        d.driver.suppress_bind_attrs = true;
        d.probe = Some(probe);
        check(p::__platform_driver_register(d, owner))
    }
}
pub(crate) unsafe fn unregister() {
    unsafe {
        FreezableWork::drain(REAP.ptr());
        p::platform_driver_unregister(DRIVER.ptr())
    }
}
unsafe fn device(ep: usize, usage: DmaUse) -> Ret<*mut b::device> {
    unsafe {
        let np = if ep == VCU {
            of_find_node_opts_by_path(c"/vcu@16000000".as_ptr(), null_mut())
        } else {
            b::of_find_compatible_node(
                null_mut(),
                ptr::null(),
                PORTS.get(ep).ok_or(INVALID)?.as_ptr(),
            )
        };
        if np.is_null() {
            return Err(NO_DEV);
        }
        let pd = kmi::ffi::of_find_device_by_node(np);
        if pd.is_null() {
            return Err(NO_DEV);
        }
        let dev = &raw mut (*pd).dev;
        let domain = iommu_get_domain_for_dev(dev);
        if !b::device_is_bound(dev)
            || (ep != VCU && (*dev).parent != *DEV.ptr())
            || domain.is_null()
        {
            b::put_device(dev);
            return Err(NO_DEV);
        }
        if (*domain).kind & 2 == 0
            || (*domain).forced == 0
            || !limits(ep).is_some_and(|(lo, hi)| (*domain).first == lo && (*domain).last == hi - 1)
        {
            b::put_device(dev);
            return Err(RANGE);
        }
        if !usage.votes(ep) {
            return Ok(dev);
        }
        let rc = __pm_runtime_resume(dev, 4);
        if rc < 0 {
            __pm_runtime_suspend(dev, 4);
            b::put_device(dev);
            return Err(rc);
        }
        Ok(dev)
    }
}

// Runtime PM activates supplier SMI LARBs. A RAW buffer may have been
// allocated on port416, so also vote the consuming engines.
pub(super) struct State {
    routes: [[*mut b::device; 12]; 6],
    maps: *mut Mapping,
    pending: bool,
}
unsafe fn routes(st: &mut Locked, node: usize, on: bool) -> Ret {
    unsafe {
        let ports: &[usize] = match node {
            ISP => &[0, 1, 2, 3, 4],
            DIP => &[5, 6],
            MFB => &[5],
            RSC => &[9],
            MDP => &[10, 11, 5, 6],
            CCU_ROUTE => &[7, 8],
            _ => return Err(INVALID),
        };
        if on {
            for &ep in ports {
                let route = st.dma.routes[node].get_mut(ep).ok_or(INVALID)?;
                match device(ep, DmaUse::Route) {
                    Ok(dev) => *route = dev,
                    Err(e) => {
                        routes(st, node, false)?;
                        return Err(e);
                    }
                }
            }
        } else {
            for &ep in ports.iter().rev() {
                let dev = mem::replace(st.dma.routes[node].get_mut(ep).ok_or(INVALID)?, null_mut());
                if !dev.is_null() {
                    __pm_runtime_suspend(dev, 4);
                    b::put_device(dev)
                }
            }
        }
        Ok(())
    }
}

pub(crate) unsafe fn activate(st: &mut Locked, node: usize) -> Ret {
    unsafe {
        power::get(st)?;
        if let Err(e) = routes(st, node, true) {
            power::put(st);
            return Err(e);
        }
        Ok(())
    }
}
pub(crate) unsafe fn deactivate(st: &mut Locked, node: usize) {
    unsafe {
        if !FAILED.load(Acquire) {
            let _ = routes(st, node, false);
            power::put(st);
        }
    }
}

struct Mapping {
    next: *mut Mapping,
    buf: *mut Buf,
    ep: usize,
    dev: *mut b::device,
    attachment: *mut c_void,
    table: *mut Table,
    start: u64,
    refs: u32,
    persistent: bool,
}
// Peers have readiness getters but no last-close notification. Each
// queued retry owns a module reference until the callback runs.
static REAP: Storage<FreezableWork> = Storage::zeroed();
unsafe extern "C" fn reap(_: *mut b::work_struct) {
    unsafe {
        let _ = LOCK.with(|st| {
            st.dma.pending = false;
            reclaim(st);
            Ok(())
        });
        b::module_put((*FOPS.ptr()).owner);
    }
}
unsafe fn attach(m: &mut Mapping) -> Ret {
    unsafe {
        // MTK maps page tables in RAM, flushes active M4Us and invalidates
        // suspended M4Us on resume. A mapping owns only the device reference.
        m.dev = device(m.ep, DmaUse::Mapping)?;
        m.attachment = checked(dma_buf_attach(m.buf, m.dev))?;
        m.table = checked(dma_buf_map_attachment_unlocked(m.attachment, 0))?;
        let mut sg = (*m.table).list;
        let count = (*m.table).nents;
        if count == 0 || sg.is_null() {
            return Err(RANGE);
        }
        m.start = (*sg).dma;
        let size = (*m.buf).size as u64;
        if !aperture(m.ep, m.start, size) {
            return Err(RANGE);
        }
        let mut pos = 0u64;
        for index in 0..count {
            if (*sg).dma != m.start.checked_add(pos).ok_or(RANGE)? {
                return Err(RANGE);
            }
            pos = pos
                .checked_add((*sg).len as u64)
                .filter(|&n| n <= size)
                .ok_or(RANGE)?;
            if index + 1 < count {
                if (*sg).link & 2 != 0 {
                    return Err(RANGE);
                }
                sg = sg.add(1);
                if (*sg).link & 1 != 0 {
                    sg = ((*sg).link & !3) as *mut Sg
                }
            }
        }
        if pos != size {
            return Err(RANGE);
        }
        Ok(())
    }
}
unsafe fn unmap(m: *mut Mapping) {
    unsafe {
        if !(*m).table.is_null() {
            dma_buf_unmap_attachment_unlocked((*m).attachment, (*m).table, 0)
        }
        if !(*m).attachment.is_null() {
            dma_buf_detach((*m).buf, (*m).attachment)
        }
        if !(*m).dev.is_null() {
            b::put_device((*m).dev)
        }
        dma_buf_put((*m).buf);
        free(m);
    }
}
pub(crate) unsafe fn reclaim(st: &mut Locked) {
    unsafe {
        if FAILED.load(Acquire) {
            return;
        }
        let local = st.users[..4].iter().any(|n| *n != 0) || st.mdp.jobs != 0;
        let active = local || chopin_cam_sensor_get_active() > 0;
        let ccu = st.ccu;
        let mut retry = false;
        let mut maps = mem::replace(&mut st.dma.maps, null_mut());
        let mut link = &raw mut maps;
        while !(*link).is_null() {
            let m = *link;
            let in_use = match (*m).ep {
                7 | 8 => ccu,
                VCU => false,
                _ => active,
            };
            if (*m).refs == 0 && !(in_use && (*m).persistent) {
                *link = (*m).next;
                unmap(m);
            } else {
                retry |= (*m).refs == 0 && (!local || matches!((*m).ep, 7 | 8));
                link = &raw mut (*m).next
            }
        }
        st.dma.maps = maps;
        if st.power.retained() {
            power::retry_close(st);
        }
        if retry {
            schedule_reap(st);
        }
    }
}

pub(super) unsafe fn schedule_reap(st: &mut Locked) {
    unsafe {
        if !st.dma.pending {
            st.dma.pending = true;
            b::__module_get((*FOPS.ptr()).owner);
            FreezableWork::queue(REAP.ptr(), b::__msecs_to_jiffies(1000) as usize);
        }
    }
}
unsafe fn mapping(
    st: &mut Locked,
    buf: *mut Buf,
    ep: usize,
    persistent: bool,
) -> Ret<*mut Mapping> {
    unsafe {
        let mut cur = st.dma.maps;
        while !cur.is_null() {
            if (*cur).buf == buf && (*cur).ep == ep {
                (*cur).refs = (*cur).refs.checked_add(1).ok_or(RANGE)?;
                (*cur).persistent |= persistent;
                return Ok(cur);
            }
            cur = (*cur).next;
        }
        let m = alloc::<Mapping>(1)?;
        if get_file_active(&raw mut (*buf).file).is_null() {
            free(m);
            return Err(NOENT);
        }
        (*m).buf = buf;
        (*m).ep = ep;
        (*m).persistent = persistent;
        (*m).refs = 1;
        if let Err(e) = attach(&mut *m) {
            unmap(m);
            return Err(e);
        }
        (*m).next = st.dma.maps;
        st.dma.maps = m;
        Ok(m)
    }
}
pub(crate) unsafe fn span(st: &mut Locked, base: u32, len: u64) -> bool {
    unsafe {
        let mut m = st.dma.maps;
        while !m.is_null() {
            let start = (*m).start as u32;
            if !matches!((*m).ep, 7 | 8 | VCU)
                && base >= start
                && len <= (*(*m).buf).size as u64
                && (base - start) as u64 <= (*(*m).buf).size as u64 - len
            {
                return true;
            }
            m = (*m).next
        }
        false
    }
}
struct Lease {
    next: *mut Lease,
    map: *mut Mapping,
}
#[derive(Default)]
pub(crate) struct Pins(*mut Lease);
impl Pins {
    pub(crate) unsafe fn span(&mut self, st: &mut Locked, base: u32, len: u64) -> Ret {
        unsafe {
            let mut m = st.dma.maps;
            while !m.is_null() {
                let start = (*m).start as u32;
                let size = (*(*m).buf).size as u64;
                if !matches!((*m).ep, 7 | 8 | VCU)
                    && base >= start
                    && len <= size
                    && (base - start) as u64 <= size - len
                {
                    self.hold(st, (*m).buf, (*m).ep, false)?;
                    return Ok(());
                }
                m = (*m).next;
            }
            Err(RANGE)
        }
    }
    unsafe fn hold(&mut self, st: &mut Locked, buf: *mut Buf, ep: usize, keep: bool) -> Ret<u64> {
        unsafe {
            let mut cur = self.0;
            while !cur.is_null() {
                let m = (*cur).map;
                if (*m).buf == buf && (*m).ep == ep {
                    return Ok((*m).start);
                }
                cur = (*cur).next;
            }
            let l = alloc::<Lease>(1)?;
            let m = match mapping(st, buf, ep, keep) {
                Ok(m) => m,
                Err(e) => {
                    free(l);
                    return Err(e);
                }
            };
            (*l).map = m;
            (*l).next = self.0;
            self.0 = l;
            Ok((*m).start)
        }
    }
    pub(crate) unsafe fn fd(
        &mut self,
        st: &mut Locked,
        fd: i32,
        ep: usize,
        offset: u32,
        end: bool,
    ) -> Ret<u32> {
        unsafe {
            let buf = checked(dma_buf_get(fd))?;
            let rc = if offset as usize > (*buf).size || (!end && offset as usize == (*buf).size) {
                Err(RANGE)
            } else {
                self.hold(st, buf, ep, false)
                    .and_then(|v| (v as u32).checked_add(offset).ok_or(RANGE))
            };
            dma_buf_put(buf);
            rc
        }
    }
    pub(crate) unsafe fn clear(&mut self, st: &mut Locked) {
        unsafe {
            while !self.0.is_null() {
                let l = self.0;
                self.0 = (*l).next;
                (*(*l).map).refs = (*(*l).map).refs.saturating_sub(1);
                free(l)
            }
            reclaim(st)
        }
    }
}

struct Handle {
    next: *mut Handle,
    id: u32,
    refs: u32,
    buf: *mut Buf,
    pins: Pins,
    label: [u8; 64],
    node: u32,
    channel: u32,
    fd: i32,
}
pub(crate) struct Client {
    head: *mut Handle,
    name: [u8; 48],
}
unsafe fn drop_handle(st: &mut Locked, link: *mut *mut Handle) {
    unsafe {
        let h = *link;
        *link = (*h).next;
        (*h).pins.clear(st);
        dma_buf_put((*h).buf);
        free(h)
    }
}
pub(crate) unsafe fn release(st: &mut Locked, c: &mut Client) {
    unsafe {
        while !c.head.is_null() {
            drop_handle(st, &mut c.head)
        }
    }
}
unsafe fn find(c: &mut Client, id: u32) -> Ret<*mut *mut Handle> {
    unsafe {
        let mut l = &raw mut c.head;
        while !(*l).is_null() {
            if (**l).id == id {
                return Ok(l);
            }
            l = &raw mut (**l).next
        }
        Err(INVALID)
    }
}
// One DMA-BUF reference, independent of any ION handle or installed fd.
struct BufRef(*mut Buf);
impl Drop for BufRef {
    fn drop(&mut self) {
        unsafe { dma_buf_put(self.0) }
    }
}

unsafe fn take(c: &mut Client, buf: BufRef) -> Ret<u32> {
    unsafe {
        let mut h = c.head;
        let mut id = 1;
        while !h.is_null() {
            if (*h).buf == buf.0 {
                (*h).refs = (*h).refs.checked_add(1).ok_or(RANGE)?;
                return Ok((*h).id);
            }
            id = id.max((*h).id.saturating_add(1));
            h = (*h).next;
        }
        if id > i32::MAX as u32 {
            return Err(RANGE);
        }
        let h = alloc::<Handle>(1)?;
        (*h).id = id;
        (*h).refs = 1;
        (*h).buf = buf.0;
        mem::forget(buf); // drop_handle now owns the reference.
        (*h).next = c.head;
        c.head = h;
        Ok(id)
    }
}
unsafe fn drop_id(st: &mut Locked, c: &mut Client, id: u32) -> Ret {
    unsafe {
        let l = find(c, id)?;
        (**l).refs = (**l).refs.checked_sub(1).ok_or(INVALID)?;
        if (**l).refs == 0 {
            drop_handle(st, l)
        }
        Ok(())
    }
}
pub(crate) unsafe fn isp_pin(st: &mut Locked, c: &mut Client, nr: u32, arg: usize) -> Ret {
    unsafe {
        let node = words::<1>(arg)?[0];
        if node >= 18 {
            return Err(INVALID);
        }
        if matches!(nr, 30 | 47) {
            let mut l = &raw mut c.head;
            while !(*l).is_null() {
                if (**l).node == node {
                    drop_handle(st, l)
                } else {
                    l = &raw mut (**l).next
                }
            }
            return Ok(());
        }
        let [_, ch, fd] = words::<3>(arg)?;
        let fd = fd as i32;
        if ch >= 77 || fd < 0 {
            return Err(INVALID);
        }
        let mut l = &raw mut c.head;
        while !(*l).is_null() {
            let h = *l;
            if ((*h).node, (*h).channel, (*h).fd) == (node, ch, fd) {
                if matches!(nr, 28 | 46) {
                    (*h).refs = (*h).refs.checked_sub(1).ok_or(INVALID)?;
                    if (*h).refs == 0 {
                        drop_handle(st, l)
                    }
                    return Ok(());
                }
                let buf = checked(dma_buf_get(fd))?;
                dma_buf_put(buf);
                if (*h).buf == buf {
                    let refs = (*h).refs.checked_add((nr != 48) as u32).ok_or(RANGE)?;
                    pin_address(st, h, nr, arg)?;
                    (*h).refs = refs;
                    return Ok(());
                }
                (*h).fd = -1;
            }
            l = &raw mut (*h).next;
        }
        if matches!(nr, 28 | 46 | 48) {
            return Err(NOENT);
        }
        let buf = checked(dma_buf_get(fd))?;
        let h = match alloc::<Handle>(1) {
            Ok(h) => h,
            Err(e) => {
                dma_buf_put(buf);
                return Err(e);
            }
        };
        (*h).node = node;
        (*h).fd = fd;
        (*h).channel = ch;
        (*h).refs = 1;
        (*h).buf = buf;
        (*h).next = c.head;
        c.head = h;
        let rc = pin_address(st, h, nr, arg);
        if rc.is_err() {
            drop_handle(st, &mut c.head)
        }
        rc
    }
}
unsafe fn pin_address(st: &mut Locked, h: *mut Handle, nr: u32, arg: usize) -> Ret {
    unsafe {
        if nr == 27 {
            return Ok(());
        }
        let ep = match (*h).node {
            4 | 7 => 1,
            5 | 8 => 3,
            6 | 9 => 2,
            10..=17 => 4,
            _ => 0,
        };
        let addr = (*h).pins.hold(st, (*h).buf, ep, true)?;
        put(arg.wrapping_add(16), &addr)?;
        put(arg.wrapping_add(32), &((*(*h).buf).size as u32))
    }
}
// VFS keeps c live through the ioctl. Concurrent ioctls may mutate its list,
// so form the exclusive borrow only inside the session lock.
unsafe fn with_client<T>(
    c: *mut Client,
    f: impl FnOnce(&mut Locked, &mut Client) -> Ret<T>,
) -> Ret<T> {
    LOCK.with(|st| {
        if st.power.prepared() {
            return Err(AGAIN);
        }
        unsafe { f(st, &mut *c) }
    })
}

unsafe fn custom(c: *mut Client, arg: usize, compat: bool) -> Ret {
    unsafe {
        let (ty, ptr) = if compat {
            let w = words::<2>(arg)?;
            (w[0], w[1] as usize)
        } else {
            let w = words::<4>(arg)?;
            (w[0], wide(&w, 2))
        };
        let sub = words::<1>(ptr)?[0];
        if (ty, sub) == (0, 0) {
            let id = words::<3>(ptr)?[2];
            let w = words::<2>(ptr.wrapping_add(if compat { 16 } else { 24 }))?;
            let buf = with_client(c, |_, c| {
                let buf = (**find(c, id)?).buf;
                if w[0] as usize > (*buf).size || w[1] > 8 {
                    return Err(INVALID);
                }
                if get_file_active(&raw mut (*buf).file).is_null() {
                    return Err(NOENT);
                }
                Ok(BufRef(buf))
            })?;
            check(dma_buf_begin_cpu_access(buf.0, 0))?;
            return check(dma_buf_end_cpu_access(buf.0, 0));
        }
        with_client(c, |st, c| {
            if (ty, sub) == (0, 4) {
                return copy_in(c.name.as_mut_ptr(), ptr.wrapping_add(8), 48);
            }
            let id = words::<3>(ptr)?[2];
            let h = *find(c, id)?;
            let buf = (*h).buf;
            let data = ptr.checked_add(if compat { 12 } else { 16 }).ok_or(FAULT)?;
            match (ty, sub) {
                (1, 1) => copy_in((*h).label.as_mut_ptr(), data, 64),
                (1, 2) => put(data, &(*h).label),
                (1, 0 | 5 | 8) => {
                    let [port, secure] = words::<2>(data)?;
                    if secure != 0 {
                        return Err(UNSUPPORTED);
                    }
                    if sub != 8 {
                        return Ok(());
                    }
                    let ep = endpoint(port).ok_or(UNSUPPORTED)?;
                    let addr = (*h).pins.hold(st, buf, ep, true)?;
                    let out = ptr.checked_add(if compat { 32 } else { 40 }).ok_or(FAULT)?;
                    put(out, &addr)?;
                    if compat {
                        put(out.wrapping_add(8), &((*buf).size as u32))
                    } else {
                        put(out.wrapping_add(8), &(*buf).size)
                    }
                }
                _ => Err(UNSUPPORTED),
            }
        })
    }
}
pub(crate) unsafe fn ioctl(c: *mut Client, nr: u32, size: usize, arg: usize) -> Ret {
    unsafe {
        if power::preparing() {
            return Err(AGAIN);
        }
        match nr {
            0 | 5 => {
                let (buf, off) = if nr == 5 {
                    (checked(dma_buf_get(words::<2>(arg)?[1] as i32))?, 0)
                } else {
                    let (len, mask, flags) = if size == 20 {
                        let w = words::<5>(arg)?;
                        (w[0] as usize, w[2], w[3])
                    } else {
                        let w = words::<8>(arg)?;
                        (wide(&w, 0), w[4], w[5])
                    };
                    if len == 0 || mask & 0x1401 == 0 {
                        return Err(INVALID);
                    }
                    let name = if flags & 1 != 0 {
                        c"system"
                    } else {
                        c"system-uncached"
                    };
                    let heap = dma_heap_find(name.as_ptr());
                    if heap.is_null() {
                        return Err(NO_DEV);
                    }
                    let buf = dma_heap_buffer_alloc(heap, len, 0x80002, 0);
                    dma_heap_put(heap);
                    (checked(buf)?, if size == 20 { 16 } else { 24 })
                };
                let buf = BufRef(buf);
                with_client(c, |st, c| {
                    let id = take(c, buf)?;
                    if let Err(e) = put(arg.wrapping_add(off), &id) {
                        drop_id(st, c, id)?;
                        return Err(e);
                    }
                    Ok(())
                })
            }
            1 => with_client(c, |st, c| drop_id(st, c, words::<1>(arg)?[0])),
            2 | 4 => with_client(c, |_, c| {
                let h = *find(c, words::<1>(arg)?[0])?;
                let fd = get_unused_fd_flags(0x80000);
                check(fd)?;
                if let Err(e) = put(arg.wrapping_add(4), &fd) {
                    put_unused_fd(fd as _);
                    return Err(e);
                }
                let file = get_file_active(&raw mut (*(*h).buf).file);
                if file.is_null() {
                    put_unused_fd(fd as _);
                    return Err(NOENT);
                }
                fd_install(fd as _, file);
                Ok(())
            }),
            6 => custom(c, arg, size == 8),
            7 => {
                let buf = BufRef(checked(dma_buf_get(words::<2>(arg)?[1] as i32))?);
                check(dma_buf_end_cpu_access(buf.0, 0))
            }
            8 => {
                let w = words::<6>(arg)?;
                let data = wide(&w, 2);
                let count = if data == 0 { 3 } else { w[0].min(3) };
                if count == 0 {
                    return Err(INVALID);
                }
                if data != 0 {
                    for (i, (name, id)) in [
                        (c"ion_mm_heap_for_camera", 12u32),
                        (c"ion_mm_heap", 10),
                        (c"ion_system_heap", 0),
                    ]
                    .iter()
                    .take(count as usize)
                    .enumerate()
                    {
                        let mut row = [0u8; 52];
                        row[..name.to_bytes().len()].copy_from_slice(name.to_bytes());
                        row[32..36].copy_from_slice(&id.to_le_bytes());
                        row[36..40].copy_from_slice(&id.to_le_bytes());
                        put(data.wrapping_add(52 * i), &row)?;
                    }
                }
                put(arg, &count)
            }
            _ => Err(NOTTY),
        }
    }
}

// CCU always locks its session before ISP LOCK. ISP never calls back into
// the session, including during prepare_suspend and last-close reclamation.
const CCU_ROUTE: usize = 5;
pub(super) unsafe extern "C" fn ccu_power(on: bool) -> i32 {
    errno(LOCK.with(|st| unsafe {
        if !ONLINE.load(Acquire) {
            return Err(NO_DEV);
        }
        if on != st.ccu {
            if on {
                activate(st, CCU_ROUTE)?;
                st.ccu = true;
            } else {
                st.ccu = false;
                deactivate(st, CCU_ROUTE);
                reclaim(st);
            }
        }
        Ok(())
    }))
}

// Pin both the dma_buf and its IOVA. An ION close can precede CCU release.
pub(super) unsafe extern "C" fn chopin_cam_isp_ccu_lookup(
    fd: i32,
    out: *mut *mut c_void,
    size: *mut usize,
    low: *mut u32,
) -> i32 {
    if out.is_null() || size.is_null() || low.is_null() {
        return INVALID;
    }
    errno(LOCK.with(|st| unsafe {
        if !ONLINE.load(Acquire) {
            return Err(NO_DEV);
        }
        let buf = checked(dma_buf_get(fd))?;
        let mut m = st.dma.maps;
        while !m.is_null() {
            if (*m).ep == 7 && (*m).buf == buf && (*m).refs < u32::MAX {
                (*m).refs += 1;
                *out = buf.cast();
                *size = (*buf).size;
                *low = (*m).start as u32;
                return Ok(());
            }
            m = (*m).next;
        }
        dma_buf_put(buf);
        Err(-18)
    }))
}
pub(super) unsafe extern "C" fn ccu_put(buf: *mut c_void) {
    let _ = LOCK.with(|st| unsafe {
        let mut m = st.dma.maps;
        while !m.is_null() {
            if (*m).ep == 7 && (*m).buf == buf.cast() {
                (*m).refs = (*m).refs.saturating_sub(1);
                break;
            }
            m = (*m).next;
        }
        dma_buf_put(buf.cast());
        reclaim(st);
        Ok(())
    });
}
