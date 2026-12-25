// SPDX-License-Identifier: GPL-2.0-only
use crate::{
    cam_ccu::{self as arc, Running, Timer},
    hw_traits::{Delay, HwError as Error, HwResult as Result, Mmio},
    kmi::{
        self,
        ffi::Borrowed,
        firmware::{self, FirmwareGuard},
    },
    loader::{Allocation, Pin, Provider},
    mailbox,
};
use core::ffi::c_void;
use kernel::bindings as b;

#[derive(Clone, Copy)]
pub(crate) struct Bank(*mut c_void, usize);
impl Bank {
    unsafe fn map(dev: *mut b::device, addr: u64, len: usize) -> Result<Self> {
        let base = unsafe { b::devm_ioremap(dev, addr, len as u64) };
        if base.is_null() {
            return Err(Error::Errno(-12));
        }
        Ok(Self(base, len))
    }
    fn region(&self) -> kmi::io::MmioRegion<'_> {
        // SAFETY: devres unmaps after remove drains the mutex and IRQ.
        unsafe { kmi::io::MmioRegion::new(self.0, self.1) }
    }
}
impl Mmio for Bank {
    fn read32(&mut self, off: usize) -> Result<u32> {
        self.region().read32(off).map_err(Error::Errno)
    }
    fn write32(&mut self, off: usize, value: u32) -> Result {
        self.region().write32(off, value).map_err(Error::Errno)
    }
}
pub(crate) struct Clock;
impl Delay for Clock {
    fn delay_us(&mut self, us: u32) {
        unsafe {
            if us <= 10 {
                b::__udelay(us as _)
            } else {
                b::usleep_range_state(us as _, us.saturating_add(20) as _, b::TASK_UNINTERRUPTIBLE)
            }
        }
    }
}
impl Timer for Clock {
    fn now_us(&self) -> u64 {
        unsafe { b::ktime_get() as u64 / 1000 }
    }
}

enum Control {
    Shared { _pin: Pin },
    Private { _buf: Allocation },
}
pub(crate) struct Device {
    dev: *mut b::device,
    regs: Bank,
    program: Bank,
    data: Bank,
    cg: Bank,
    top: Bank,
    spm: Bank,
    infra: Bank,
    irq: u32,
    session: arc::Session<Control, Allocation, (Running, mailbox::Lease)>,
    fw: Option<FirmwareGuard>,
    vote: Option<Provider>,
    clocked: bool,
    users: usize,
}
impl Device {
    pub(crate) unsafe fn probe(pd: *mut b::platform_device) -> Result<Self> {
        unsafe {
            let dev = &raw mut (*pd).dev;
            let regs = Bank::map(dev, 0x1a101000, 4096)?;
            let data = Bank::map(dev, 0x1a120000, 0x20000)?;
            let program = Bank::map(dev, 0x1a140000, 0x20000)?;
            let irq = mailbox::register(pd, regs, data)?;
            Ok(Self {
                dev,
                regs,
                data,
                program,
                irq,
                cg: Bank::map(dev, 0x1a000000, 4096)?,
                spm: Bank::map(dev, 0x10006000, 4096)?,
                top: Bank::map(dev, 0x10000000, 4096)?,
                infra: Bank::map(dev, 0x10001000, 4096)?,
                session: Default::default(),
                fw: None,
                vote: None,
                clocked: false,
                users: 0,
            })
        }
    }
    pub(crate) fn open(&mut self) -> Result {
        self.users = self.users.checked_add(1).ok_or(Error::Range)?;
        if self.users == 1 {
            mailbox::reset();
        }
        Ok(())
    }
    pub(crate) fn release(&mut self) -> Result {
        self.users = self.users.checked_sub(1).ok_or(Error::Invalid)?;
        // SIGKILL skips the HAL's power-off ioctl. Reset ARC before
        // dropping its DMA buffers, and only after the final descriptor.
        if self.users == 0 {
            self.halt()?;
        }
        Ok(())
    }
    pub(crate) fn ready(&self) -> bool {
        self.vote.is_some()
    }
    fn powered(&mut self) -> Result {
        arc::powered(&mut self.spm, &mut self.top, &mut self.infra)
    }
    pub(crate) fn import(&mut self, ids: &[u32]) -> Result {
        self.session.import(ids, |fd| {
            Pin::lookup(fd).map(|(n, addr, p)| (n, addr, Control::Shared { _pin: p }))
        })
    }
    pub(crate) fn allocate(&mut self, on: bool, length: u32, cached: u32) -> Result {
        self.session.allocate(on, length, cached, || {
            Allocation::new(arc::Port::Code, 8 << 20)
        })
    }
    pub(crate) fn load(&mut self, which: u32) -> Result {
        self.session.idle()?;
        if which > 1 {
            return Err(Error::Invalid);
        }
        if which == 0 {
            if !self.session.awake() {
                return Err(Error::Errno(-112));
            }
            self.powered()?;
        }
        if self.fw.is_none() {
            let fw = arc::request_firmware([firmware::CCU, firmware::CCU_LEGACY], |spec| {
                FirmwareGuard::request(unsafe { Borrowed::new(self.dev) }, spec)
            })
            .map_err(Error::Errno)?;
            verify(fw.as_slice())?;
            arc::Image::parse(fw.as_slice())?;
            self.fw = Some(fw);
        }
        let image = arc::Image::parse(self.fw.as_ref().ok_or(Error::NoDev)?.as_slice())?;
        self.session.load(which, |code| match code {
            Some(buf) => buf.load(&image),
            None => arc::internal(
                &mut self.regs,
                &mut self.program,
                &mut self.data,
                &mut Clock,
                &image,
            ),
        })
    }
    pub(crate) fn power(&mut self, state: u32, log: [u32; 2]) -> Result {
        if matches!(state, 0 | 3 | 4) {
            return self.shutdown();
        }
        self.session.check_power(state, log)?;
        if self.ready() {
            self.shutdown()?;
        }
        mailbox::reset();
        self.vote = Some(Provider::vote()?);
        self.session.powered(log);
        let result = (|| {
            self.powered()?;
            if let Err(e) = arc::Gate::set(&mut self.cg, true) {
                arc::Gate::set(&mut self.cg, false)?;
                return Err(e);
            }
            self.clocked = true;
            arc::wake(&mut self.regs, log)
        })();
        if result.is_err() {
            self.shutdown()?;
        }
        result
    }
    pub(crate) fn run(&mut self, args: [u32; 6]) -> Result {
        // A duplicate RUN must not tear down the current controller.
        if self.session.running().is_ok() {
            return Err(Error::Errno(-112));
        }
        let result = self.start(args);
        if result.is_err() {
            self.shutdown()?;
        }
        result
    }
    fn start(&mut self, args: [u32; 6]) -> Result {
        let map = self.session.mapping(args)?;
        self.powered()?;
        let image = arc::Image::parse(self.fw.as_ref().ok_or(Error::NoDev)?.as_slice())?;
        let mut lease = None;
        let result = arc::handshake(
            &mut self.regs,
            &mut self.data,
            &mut Clock,
            &image,
            map,
            |stage| match stage {
                arc::IrqStage::Acknowledge => lease = Some(mailbox::Lease::new(self.irq)),
                arc::IrqStage::Receive => {
                    if let Some(irq) = &lease {
                        irq.receive()
                    }
                }
            },
        );
        match result.and_then(|running| lease.take().map(|irq| (running, irq)).ok_or(Error::Io)) {
            Ok(live) => {
                self.session.started(live);
                Ok(())
            }
            Err(e) => Err(e),
        }
    }
    // Preserve the standalone kernel entry point, using the same staged boot
    // with private coherent control and reference buffers instead of HAL fds.
    pub(crate) fn boot(&mut self) -> Result {
        if self.session.running().is_ok() {
            return Ok(());
        }
        if self.users != 0 {
            return Err(Error::Busy);
        }
        self.halt()?;
        let result = (|| {
            let mut addr = [0u32; 2];
            self.session.import(&[0, 1], |i| {
                let size = if i == 0 { 4 << 20 } else { 8 << 20 };
                let (dma, buf) = Allocation::new(arc::Port::Control, size)?;
                *addr.get_mut(i as usize).ok_or(Error::Invalid)? = dma as u32;
                Ok((size, dma as u32, Control::Private { _buf: buf }))
            })?;
            let [ctrl, base] = addr;
            let reference = base.wrapping_add(0x3fffff) & !0x3fffff;
            self.allocate(true, 8 << 20, 0)?;
            self.load(1)?;
            self.power(1, [ctrl, ctrl.wrapping_add(1 << 20)])?;
            self.load(0)?;
            self.run([0, 0, ctrl, reference, 4, ctrl.wrapping_add(2 << 20)])
        })();
        if result.is_err() {
            self.halt()?;
        }
        result
    }
    fn shutdown(&mut self) -> Result {
        if !self.ready() {
            return Ok(());
        }
        let mut stop = Ok(());
        if self.clocked {
            self.powered()?;
            if let Some((running, lease)) = self.session.stop() {
                stop = running.stop(&mut self.regs, &mut Clock);
                drop(lease);
            }
            // On a failed stop still force reset before dropping any DMA pin.
            arc::hold(&mut self.regs, &mut Clock)?;
            arc::Gate::set(&mut self.cg, false)?;
            self.clocked = false;
        }
        if let Some(vote) = &self.vote {
            vote.power(false)?;
        }
        self.vote = None;
        self.session.off();
        stop
    }
    pub(crate) fn halt(&mut self) -> Result {
        let rc = self.shutdown();
        if !self.ready() {
            self.session.release()?;
            self.fw = None;
        }
        rc
    }
    pub(crate) fn sizes(&mut self) -> Result<[u32; 6]> {
        self.session.running()?;
        self.powered()?;
        self.session.running()?.0.sizes(&mut self.regs)
    }
    pub(crate) fn send(&mut self, q: arc::Request, bytes: &mut [u8]) -> Result {
        self.session.running()?;
        self.powered()?;
        self.session
            .running()?
            .0
            .send(&mut self.regs, &mut self.data, &mut Clock, q, bytes)
    }
    pub(crate) fn remove(mut self) {
        if self.halt().is_err() && self.ready() {
            drop(self.session.stop());
            core::mem::forget(self);
            kernel::pr_err!("CCU reset unconfirmed, retaining DMA mappings\n");
        }
    }
}
// Pin the private vendor image, including the shared-RAM layout and code.
fn verify(bytes: &[u8]) -> Result {
    unsafe extern "C" {
        fn sha256(data: *const u8, len: usize, out: *mut u8);
    }
    let mut digest = [0; 32];
    unsafe { sha256(bytes.as_ptr(), bytes.len(), digest.as_mut_ptr()) }
    if digest
        != [
            0xf4, 0x8b, 0x4c, 0x3b, 0x5f, 0x53, 0x8f, 0x81, 0x40, 0x29, 0x12, 0x4f, 0x63, 0xd5,
            0xe8, 0x79, 0x62, 0x8d, 0x78, 0x28, 0xe9, 0x60, 0xc6, 0xe9, 0xca, 0xe0, 0xca, 0x17,
            0x94, 0x80, 0xa0, 0x8e,
        ]
    {
        return Err(Error::Errno(-74));
    }
    Ok(())
}
