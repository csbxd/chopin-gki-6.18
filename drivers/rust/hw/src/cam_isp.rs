// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 ISP6s power, bus protection, frame and command validation.
#![forbid(unsafe_code)]

use crate::hw_traits::{HwError, HwResult};
use core::num::NonZeroUsize;

#[path = "../../camera/chopin_cam_isp/tables.rs"]
pub mod tables;

const STATUS: [usize; 2] = [0x16c, 0x170];
const CONTROL: u32 = 0x111f;
const ON: u32 = 0xd;
const OFF: u32 = 0x1112;
const DIS: u32 = 1 << 20;
const PARENTS: u32 = DIS | (1 << 19);
const CAM_MAIN: u32 = 1 << 23;
const ALL: u32 = CAM_MAIN | (7 << 24) | (7 << 12);
const HOST_DOWN: HwError = HwError::Errno(-112);

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Bank {
    Spm,
    Infra,
    Gate(usize),
    Engine(usize),
}

/// The adapter supplies the monotonic deadline and the mapped register banks.
pub trait Fabric {
    /// Vote the TOPCKGEN sources as a group before changing any island.
    fn enable_sources(&self) -> HwResult;
    fn disable_sources(&self);
    fn read(&self, bank: Bank, offset: usize) -> u32;
    fn write(&self, bank: Bank, offset: usize, value: u32);
    fn poll(&self, bank: Bank, offset: usize, mask: u32, want: u32, us: u64) -> HwResult;
}

#[derive(Clone, Copy)]
pub struct SetClrGate {
    bank: Bank,
    sta: usize,
    set: usize,
    clr: usize,
    bit: u32,
}
impl SetClrGate {
    const fn new(bank: Bank, sta: usize, bit: u32) -> Self {
        Self {
            bank,
            sta,
            set: sta + 4,
            clr: sta + 8,
            bit,
        }
    }
    pub fn snapshot(self, io: &impl Fabric) -> u32 {
        io.read(self.bank, self.sta) & self.bit
    }
    pub fn ungate(self, io: &impl Fabric, bits: u32) -> HwResult {
        self.apply(io, self.clr, bits & self.bit, 0)
    }
    pub fn gate(self, io: &impl Fabric, bits: u32) -> HwResult {
        self.apply(io, self.set, bits & self.bit, bits & self.bit)
    }
    fn apply(self, io: &impl Fabric, reg: usize, mask: u32, want: u32) -> HwResult {
        if mask == 0 {
            return Ok(());
        }
        io.write(self.bank, reg, mask);
        io.poll(self.bank, self.sta, mask, want, 5000)
    }
}
pub const SMI: [SetClrGate; 4] = [
    SetClrGate::new(Bank::Gate(7), 0x100, 1 << 31),
    SetClrGate::new(Bank::Gate(7), 0x110, 0x100),
    SetClrGate::new(Bank::Gate(7), 0x110, 0x1000),
    SetClrGate::new(Bank::Gate(7), 0x110, 2),
];
pub const PACKET_GATES: [SetClrGate; 5] = [
    SetClrGate::new(Bank::Engine(0), 0x100, 0x7fffffff),
    SetClrGate::new(Bank::Engine(0), 0x110, 0x2e0),
    SetClrGate::new(Bank::Engine(0), 0x120, 0x303),
    SetClrGate::new(Bank::Engine(34), 0, 0x140),
    SetClrGate::new(Bank::Engine(38), 0, 0x140),
];

#[derive(Clone, Copy)]
struct Fence {
    sta: usize,
    set: usize,
    clr: usize,
    ack: usize,
    mask: u32,
}
impl Fence {
    const fn new(sta: usize, set: usize, ack: usize, mask: u32) -> Self {
        Self {
            sta,
            set,
            clr: set + 4,
            ack,
            mask,
        }
    }
    fn isolate(self, io: &impl Fabric) -> HwResult {
        io.write(Bank::Infra, self.set, self.mask);
        io.poll(Bank::Infra, self.ack, self.mask, self.mask, 20000)?;
        if io.read(Bank::Infra, self.sta) & self.mask != self.mask {
            return Err(HwError::Io);
        }
        Ok(())
    }
    fn release(self, io: &impl Fabric) -> HwResult {
        io.write(Bank::Infra, self.clr, self.mask);
        io.poll(Bank::Infra, self.sta, self.mask, 0, 20000)
    }
}
const fn mm(mask: u32) -> Fence {
    Fence::new(0x2d0, 0x2d4, 0x2ec, mask)
}
const CAM_FENCES: [Fence; 4] = [
    Fence::new(0x710, 0x714, 0x724, 2),
    mm(0x15),
    Fence::new(0x250, 0x2a8, 0x258, 1 << 22),
    mm(0x2a),
];

#[derive(Clone, Copy)]
struct Island {
    ctl: usize,
    status: u32,
    gate: SetClrGate,
    close: u32,
    fences: &'static [Fence],
}
impl Island {
    const fn new(
        index: usize,
        ctl: usize,
        status: u32,
        gates: u32,
        close: u32,
        fences: &'static [Fence],
    ) -> Self {
        Self {
            ctl,
            status,
            gate: SetClrGate::new(Bank::Gate(index), 0, gates),
            close,
            fences,
        }
    }
    fn powered(self, io: &impl Fabric) -> HwResult<bool> {
        let value = io.read(Bank::Spm, self.ctl) & CONTROL;
        let on = match value {
            ON => true,
            OFF => false,
            _ => return Err(HwError::Busy),
        };
        if !status(io, self.status, if on { self.status } else { 0 }) {
            return Err(HwError::Busy);
        }
        Ok(on)
    }
    fn update(self, io: &impl Fabric, clear: u32, set: u32) {
        io.write(
            Bank::Spm,
            self.ctl,
            (io.read(Bank::Spm, self.ctl) & !clear) | set,
        );
        io.read(Bank::Spm, self.ctl);
    }
    fn wait(self, io: &impl Fabric, want: u32) -> HwResult {
        for reg in STATUS {
            io.poll(Bank::Spm, reg, self.status, want, 20000)?;
        }
        Ok(())
    }
    fn power_on(self, io: &impl Fabric, session: &mut Session) -> HwResult {
        if !self.powered(io)? {
            self.update(io, 0, 4);
            self.update(io, 0, 8);
            if let Err(e) = self.wait(io, self.status) {
                self.update(io, 12, 0);
                return Err(e);
            }
            session.owned |= self.status;
            self.update(io, 16, 0);
            self.update(io, 2, 0);
            self.update(io, 0, 1);
            self.update(io, 256, 0);
            io.poll(Bank::Spm, self.ctl, CONTROL, ON, 20000)?;
            let order: &[usize] = if self.status == CAM_MAIN {
                &[2, 3, 0, 1]
            } else {
                &[1, 0]
            };
            for &idx in order {
                self.fences.get(idx).ok_or(HwError::Invalid)?.release(io)?;
            }
        }
        let bits = self.gate.snapshot(io);
        *session
            .restore
            .get_mut(self.index()?)
            .ok_or(HwError::Invalid)? = bits;
        self.gate.ungate(io, bits)
    }
    fn index(self) -> HwResult<usize> {
        match self.gate.bank {
            Bank::Gate(i) => Ok(i),
            _ => Err(HwError::Invalid),
        }
    }
    fn power_off(self, io: &impl Fabric, restore: u32) -> HwResult {
        // Keep IMG LARB/SMI running until both protection acknowledgements.
        self.gate.gate(io, restore & self.close)?;
        for fence in self.fences {
            fence.isolate(io)?;
        }
        self.update(io, 0, 256);
        io.poll(Bank::Spm, self.ctl, 4096, 4096, 20000)?;
        self.update(io, 0, 2);
        self.update(io, 0, 16);
        self.update(io, 1, 0);
        self.update(io, 4, 0);
        self.update(io, 8, 0);
        self.wait(io, 0)?;
        io.poll(Bank::Spm, self.ctl, CONTROL, OFF, 20000)
    }
}
const CAM: Island = Island::new(0, 0x35c, CAM_MAIN, 0x1fcd, 0x1fcd, &CAM_FENCES);
const RAW_A: Island = Island::new(1, 0x360, 1 << 24, 7, 7, &[mm(1 << 18), mm(1 << 19)]);
const RAW_B: Island = Island::new(2, 0x364, 1 << 25, 7, 7, &[mm(1 << 20), mm(1 << 21)]);
const RAW_C: Island = Island::new(3, 0x368, 1 << 26, 7, 7, &[mm(1 << 22), mm(1 << 23)]);
const IPE: Island = Island::new(4, 0x338, 1 << 14, 0x26, 0x20, &[mm(1 << 16), mm(1 << 17)]);
const ISP2: Island = Island::new(5, 0x334, 1 << 13, 5, 4, &[mm(1 << 14), mm(1 << 15)]);
const ISP1: Island = Island::new(
    6,
    0x330,
    1 << 12,
    0x145,
    0x144,
    &[
        Fence::new(0xdc8, 0xdcc, 0xdd8, 1 << 8),
        Fence::new(0xdc8, 0xdcc, 0xdd8, 1 << 9),
    ],
);
const DOWN: [Island; 7] = [ISP1, ISP2, IPE, RAW_A, RAW_B, RAW_C, CAM];

fn status(io: &impl Fabric, mask: u32, want: u32) -> bool {
    STATUS.iter().all(|&r| io.read(Bank::Spm, r) & mask == want)
}
pub fn display_ready(io: &impl Fabric) -> bool {
    status(io, DIS, DIS)
        && io.read(Bank::Spm, 0x350) & CONTROL == ON
        && io.read(Bank::Infra, 0x2d0) & (1 << 10) == 0
}
pub fn mdp_ready(io: &impl Fabric) -> bool {
    io.read(Bank::Spm, 0x34c) & CONTROL == ON
}
pub fn check_live(io: &impl Fabric, live: bool) -> HwResult {
    let mask = if live { PARENTS | ALL } else { PARENTS };
    if display_ready(io) && mdp_ready(io) && status(io, mask, mask) {
        Ok(())
    } else {
        Err(HOST_DOWN)
    }
}
/// Codec DMA shares the two MM parents, but never needs the image islands.
pub fn codec_ready(io: &impl Fabric, failed: bool, preparing: bool) -> HwResult {
    if failed {
        return Err(HwError::Io);
    }
    if preparing {
        return Err(HwError::Again);
    }
    check_live(io, false)
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MdpIdle {
    Keep,
    DelayMs(u32),
    Deactivate,
}

/// Last close and suspend pass None to bypass the inter-frame grace period.
pub fn mdp_idle(active: bool, jobs: usize, failed: bool, elapsed_ns: Option<u64>) -> MdpIdle {
    if !active || jobs != 0 || failed {
        return MdpIdle::Keep;
    }
    match elapsed_ns {
        Some(ns) if ns < 100_000_000 => {
            let ms = (100_000_000 - ns).div_ceil(1_000_000);
            MdpIdle::DelayMs(u32::try_from(ms).unwrap_or(100))
        }
        _ => MdpIdle::Deactivate,
    }
}

/// A last fput or a supplier's runtime suspend may still be in progress.
/// Drop the adapter lock between attempts so the owner can actually leave.
pub fn drain_suspend(
    mut prepare: impl FnMut() -> Result<(), i32>,
    mut wait: impl FnMut(),
) -> Result<(), i32> {
    for _ in 0..25 {
        match prepare() {
            Err(-16) => wait(),
            result => return result,
        }
    }
    prepare()
}

pub fn seninf_live(io: &impl Fabric) -> bool {
    status(io, (1 << 19) | CAM_MAIN, (1 << 19) | CAM_MAIN)
        && io.read(Bank::Spm, CAM.ctl) & CONTROL == ON
        && CAM_FENCES
            .iter()
            .all(|f| io.read(Bank::Infra, f.sta) & f.mask == 0)
        && CAM.gate.snapshot(io) & (1 << 8) == 0
}
pub fn isp_level_mhz(mux: u32, enable: u32, cfg: u32) -> HwResult<u32> {
    let post = (cfg >> 24) & 7;
    let khz = (u64::from(cfg & 0x3fffff) * 26000) >> (14 + post);
    if mux >> 16 & 0x8f != 3 || enable & 1 == 0 || post > 4 || khz != 2_496_000 {
        return Err(HwError::Range);
    }
    Ok((khz / 4000) as u32)
}

#[derive(Default)]
struct Session {
    owned: u32,
    restore: [u32; 7],
}
impl Session {
    fn end(&self, io: &impl Fabric) -> HwResult {
        for island in DOWN {
            let restore = *self.restore.get(island.index()?).ok_or(HwError::Invalid)?;
            if self.owned & island.status != 0 {
                if !island.powered(io)? {
                    return Err(HwError::Io);
                }
                island.power_off(io, restore)?;
            } else if restore != 0 {
                island.gate.gate(io, restore)?;
            }
        }
        Ok(())
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
struct Isolation {
    mm: u32,
    mm2: u32,
}
impl Isolation {
    fn sample(io: &impl Fabric) -> Self {
        Self {
            mm: io.read(Bank::Infra, 0x2d0) & 0xffc000,
            mm2: io.read(Bank::Infra, 0xdc8) & 0x300,
        }
    }
    fn verify(self, io: &impl Fabric) -> HwResult {
        for island in DOWN {
            if island.powered(io)? {
                return Err(HwError::Busy);
            }
        }
        let now = Self::sample(io);
        // DIS may release RAW-B, IMG2 and IPE. Do not set them under scanout.
        if self == now
            || (self.mm == 0xffc000 && self.mm2 == 0x300 && now.mm == 0xcc0000 && now.mm2 == 0x300)
        {
            Ok(())
        } else {
            Err(HOST_DOWN)
        }
    }
}
enum Phase {
    Idle,
    Active {
        refs: NonZeroUsize,
        session: Session,
    },
    Retained(Session),
    Prepared(Isolation),
    Resume(Isolation),
    Fault,
}
pub struct Power(Phase);
#[derive(Default)]
pub struct Users {
    pub camera: bool,
    pub sensor: bool,
    pub ccu: bool,
    pub clocks: bool,
}

impl Default for Power {
    fn default() -> Self {
        Self(Phase::Idle)
    }
}
impl Power {
    pub fn prepared(&self) -> bool {
        matches!(self.0, Phase::Prepared(_))
    }
    pub fn faulted(&self) -> bool {
        matches!(self.0, Phase::Fault)
    }
    pub fn last(&self) -> bool {
        matches!(self.0,Phase::Active{refs,..} if refs.get()==1)
    }
    pub fn retained(&self) -> bool {
        matches!(self.0, Phase::Retained(_))
    }
    // A peer or CCF may outlive the last file reference. Keep ownership
    // until the freezable reaper observes the last external vote drop.
    pub fn retain_last(&mut self) -> HwResult {
        if !self.last() {
            return Err(HwError::Invalid);
        }
        if let Phase::Active { session, .. } = &mut self.0 {
            self.0 = Phase::Retained(core::mem::take(session));
        }
        Ok(())
    }
    pub fn active(&self) -> bool {
        matches!(self.0, Phase::Active { .. })
    }
    pub fn get(&mut self, io: &impl Fabric) -> HwResult {
        match &mut self.0 {
            Phase::Prepared(_) => return Err(HwError::Again),
            Phase::Fault => return Err(HwError::Io),
            Phase::Active { refs, .. } => {
                *refs = refs.checked_add(1).ok_or(HwError::Range)?;
                return Ok(());
            }
            Phase::Retained(session) => {
                check_live(io, true)?;
                self.0 = Phase::Active {
                    refs: NonZeroUsize::MIN,
                    session: core::mem::take(session),
                };
                return Ok(());
            }
            Phase::Resume(saved) => {
                check_live(io, false)?;
                saved.verify(io)?;
            }
            Phase::Idle => check_live(io, false)?,
        }
        let iso = Isolation::sample(io);
        let raw = if iso.mm & 0xfc0000 == 0 {
            [RAW_A, RAW_B, RAW_C]
        } else {
            [RAW_C, RAW_B, RAW_A]
        };
        let img = if iso.mm & 0x3c000 == 0 {
            [ISP1, ISP2, IPE]
        } else {
            [IPE, ISP2, ISP1]
        };
        io.enable_sources()?;
        let mut session = Session::default();
        for island in [CAM].into_iter().chain(raw).chain(img) {
            if let Err(e) = island.power_on(io, &mut session) {
                self.0 = if session.end(io).is_err() || island.powered(io).is_err() {
                    // Do not cut a source with unresolved bus protection.
                    Phase::Fault
                } else {
                    io.disable_sources();
                    Phase::Idle
                };
                return Err(e);
            }
        }
        self.0 = Phase::Active {
            refs: NonZeroUsize::MIN,
            session,
        };
        Ok(())
    }
    pub fn put(&mut self, io: &impl Fabric) -> HwResult {
        let session = match &mut self.0 {
            Phase::Active { refs, session } => {
                if let Some(left) = NonZeroUsize::new(refs.get() - 1) {
                    *refs = left;
                    return Ok(());
                }
                session
            }
            Phase::Retained(session) => session,
            _ => return Err(HwError::Invalid),
        };
        let result = session.end(io);
        self.0 = if result.is_err() {
            Phase::Fault
        } else {
            io.disable_sources();
            Phase::Idle
        };
        result
    }
    pub fn prepare(&mut self, io: &impl Fabric, users: Users) -> HwResult {
        if self.faulted() {
            return Err(HwError::Io);
        }
        if users.camera || users.sensor || users.ccu || users.clocks || self.active() {
            return Err(HwError::Busy);
        }
        if self.prepared() {
            return Ok(());
        }
        if self.retained() {
            self.put(io)?;
        }
        // Include idle firmware handoff domains, even when no file was opened.
        // Preflight every dual status pair before changing a single fence.
        let mut on = 0;
        for island in DOWN {
            if island.powered(io)? {
                on |= island.status;
            }
        }
        if on != 0 {
            check_live(io, false)?;
            if on & (7 << 24) != 0 && on & CAM_MAIN == 0 {
                return Err(HwError::Busy);
            }
            // A firmware-owned island can survive the last file close.
            // Its SMI protection handshake also needs the parent clocks.
            io.enable_sources()?;
            self.0 = Phase::Fault;
            for island in DOWN {
                if on & island.status != 0 {
                    island.power_off(io, 0)?;
                }
            }
            if !status(io, ALL, 0) {
                return Err(HwError::Io);
            }
            io.disable_sources();
        }
        self.0 = Phase::Prepared(Isolation::sample(io));
        Ok(())
    }
    pub fn post_suspend(&mut self, io: &impl Fabric) -> HwResult {
        if let Phase::Prepared(saved) = self.0 {
            self.0 = Phase::Resume(saved);
            if display_ready(io) {
                saved.verify(io)?;
            }
        }
        // There are no live leases after a successful prepare. Power up lazily.
        Ok(())
    }
}

pub const ISP: usize = 0;
pub const DIP: usize = 1;
pub const MFB: usize = 2;
pub const RSC: usize = 3;
pub const MDP: usize = 4;
pub const ION: usize = 5;
pub const SENINF: usize = 6;
pub const VCU: usize = 12;

/// Only the hardware route, never a cached page table, votes for the LARB.
#[derive(Clone, Copy)]
pub enum DmaUse {
    Mapping,
    Route,
}
impl DmaUse {
    pub fn votes(self, ep: usize) -> bool {
        matches!(self, Self::Route) && ep != VCU
    }
}

// Check direction and encoded size as well as magic and command number.
// Some commands encode a pointer but actually transfer a u32 or a pair.
pub fn decode(node: usize, cmd: u32) -> Option<(u32, usize)> {
    if *b"kDmrxIs".get(node)? != (cmd >> 8) as u8 {
        return None;
    }
    let nr = cmd & 255;
    let size = ((cmd >> 16) & 0x3fff) as usize;
    let ok = matches!(
        (node, nr, cmd >> 30, size),
        (ISP, 0 | 7 | 24, 1, 4 | 8)
            | (ISP, 1 | 2, 3, 8 | 16)
            | (ISP, 3 | 17, 1, 56)
            | (ISP, 4, 1, 16)
            | (ISP, 5, 3, 24 | 40)
            | (ISP, 9 | 10 | 12 | 13 | 18 | 43 | 44 | 49, 3, 4 | 8)
            | (ISP, 11, 2, 16)
            | (ISP, 14, 2, 36)
            | (ISP, 19 | 20 | 25 | 35 | 36 | 39, 3, 4)
            | (ISP, 21 | 41, 3, 44)
            | (ISP, 22 | 23 | 40, 3, 8)
            | (ISP, 26 | 30, 1, 4)
            | (ISP, 29, 1, 8 | 16)
            | (ISP, 27 | 28 | 46 | 47, 1, 104)
            | (ISP, 45 | 48, 3, 104)
            | (ISP, 37, 3, 260)
            | (ISP, 38, 3, 20)
            | (DIP, 0 | 5, 1, 4 | 8)
            | (DIP, 1 | 2, 3, 8 | 16)
            | (DIP, 3 | 8, 1, 24)
            | (DIP, 4, 1, 12)
            | (DIP, 6, 3, 36)
            | (DIP, 7, 3, 4 | 8)
            | (DIP, 12, 3, 12 | 24)
            | (DIP, 13, 3, 20)
            | (DIP, 14, 3, 16 | 24)
            | (DIP, 15, 3, 4)
            | (MFB, 0..=5, 0, 0)
            | (MFB, 6..=9, 3, 8 | 16)
            | (MFB, 10 | 11, 1, 28)
            | (MFB, 12 | 13, 1, 12)
            | (MFB, 14..=17, 3, 12 | 24)
            | (RSC, 0..=2, 0, 0)
            | (RSC, 3 | 4 | 9 | 12, 3, 8 | 16)
            | (RSC, 5, 1, 28)
            | (RSC, 6, 1, 12)
            | (RSC, 7, 1, 4)
            | (RSC, 8 | 11, 3, 168)
            | (RSC, 10, 2, 4)
            | (MDP, 10, 1, 4)
            | (MDP, 11, 1, 6032)
            | (MDP, 20, 1, 336)
            | (MDP, 21, 2, 48)
            | (MDP, 22 | 23, 1, 8)
            | (MDP, 24, 1, 24)
            | (ION, 0, 3, 20 | 32)
            | (ION, 1, 3, 4)
            | (ION, 2 | 4 | 5 | 7, 3, 8)
            | (ION, 6, 3, 8 | 16)
            | (ION, 8, 3, 24)
            | (SENINF, 40, 3, 24)
            | (SENINF, 60, 3, 12)
            | (SENINF, 100, 3, 44)
            | (SENINF, 105, 3, 4)
    );
    ok.then_some((nr, size))
}

// CQ_SW_PATCH publishes the master last, after all slave bases are ready.
pub fn raw_order(master: u8, slaves: u8, twin: u8) -> Option<&'static [usize]> {
    match (master, slaves, twin) {
        (0, 1, 2) => Some(&[2, 0]),
        (1, 1, 2) => Some(&[2, 1]),
        (_, 1, _) => Some(&[1, 0]),
        (_, 2, _) => Some(&[2, 1, 0]),
        _ => None,
    }
}

pub fn window(node: usize, bank: u32) -> Option<(u32, usize)> {
    Some(match (node, bank) {
        (ISP, 4..=6) => (0x1a038000 + (bank - 4) * 0x20000, 0x8000),
        (ISP, 7..=9) => (0x1a030000 + (bank - 7) * 0x20000, 0x8000),
        (ISP, 10..=17) => (0x1a090000 + (bank - 10) * 4096, 4096),
        (DIP, 1 | 5) => (if bank == 1 { 0x15021000 } else { 0x15821000 }, 0xc000),
        (MFB, 0 | 1) => (if bank == 0 { 0x15012000 } else { 0x15010000 }, 4096),
        (RSC, 0) => (0x1b003000, 4096),
        _ => return None,
    })
}

// sensor_regions contains three {start, bytes} pairs. GPIO is unavailable.
pub const SEN_RANGES: [[u32; 2]; 3] = [[0x1a004000, 0xa000], [0x11c80000, 0x10000], [u32::MAX, 0]];

// camera_mclk has u8 on, u32 MHz and u8 tg at offsets 0, 4 and 8.
// The padding bytes are unspecified, including in compat requests.
pub fn sen_mclk([on, mhz, tg]: [u32; 3]) -> Option<(u32, bool, u32)> {
    if on as u8 > 1 || mhz != 24 {
        return None;
    }
    let slot = [0, 4, 3, 2].iter().position(|&id| id == tg as u8)?;
    Some((slot as u32, on as u8 != 0, mhz * 1_000_000))
}

pub fn mmap_window(node: usize, pfn: usize, len: usize) -> bool {
    if node == SENINF {
        return SEN_RANGES[..2]
            .iter()
            .any(|&[pa, bytes]| pa as usize >> 12 == pfn && len == bytes as usize);
    }
    matches!(node, ISP | DIP)
        && len != 0
        && len & 4095 == 0
        && (0..18)
            .any(|id| window(node, id).is_some_and(|(pa, n)| pa as usize >> 12 == pfn && len <= n))
}

pub fn endpoint(port: u32) -> Option<usize> {
    Some(match port {
        416..=424 => 0,
        512..=528 => 1,
        576..=592 => 2,
        544..=560 => 3,
        448..=451 => 4,
        288..=302 | 306..=313 => 5,
        352..=366 => 6,
        704 | 452 | 453 => 7,
        736 | 425 | 426 => 8,
        644 | 645 => 9,
        64..=67 => 10,
        96..=99 => 11,
        0 | 128..=191 | 224..=287 => VCU,
        _ => return None,
    })
}

pub fn limits(ep: usize) -> Option<(u64, u64)> {
    match ep {
        7 => Some((0x244000000, 0x248000000)),
        8 => Some((0x240000000, 0x244000000)),
        VCU => Some((0x100000000, 0x1ff800000)),
        0..=11 => Some((0x200000000, 0x2ff800000)),
        _ => None,
    }
}
pub fn aperture(ep: usize, start: u64, len: u64) -> bool {
    let Some(end) = start.checked_add(len) else {
        return false;
    };
    if len == 0 || (start | len) & 4095 != 0 {
        return false;
    }
    limits(ep).is_some_and(|(lo, hi)| {
        start >= lo
            && end <= hi
            && (matches!(ep, 7 | 8) || end <= 0x240000000 || start >= 0x248000000)
    })
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Op {
    pub code: u8,
    pub pad: u8,
    pub engine: u16,
    pub off: u16,
    pub reserved: u16,
    pub value: u32,
    pub mask: u32,
}
const _: () = assert!(core::mem::size_of::<Op>() == 16);

pub fn unit(e: u16) -> Option<u32> {
    Some(match e {
        0 => 0x1f000000,
        1..=28 => 0x1f005000 + 4096 * e as u32,
        29 | 30 => 0x1f02c000 + 4096 * (e - 29) as u32,
        31 => 0x1f001000,
        32 => 0x15010000,
        33 => 0x15012000,
        34..=41 => {
            let base = if e < 38 { 0x15020000u32 } else { 0x15820000u32 };
            base.checked_add([0, 4096, 8192, 32768][(e as usize - 34) % 4])?
        }
        _ => return None,
    })
}
// mdp_ioctl_ex.c: SLOT_GROUP_NUM * 64, CMDQ_MAX_DUMP_REG_COUNT,
// CMDQ_MAX_META_COUNT and CMDQ_MAX_USER_PROP_SIZE.
pub const SLOT_COUNT: usize = 64 * 64;
pub const MAX_DUMP: u32 = 4096;
pub fn submit_size(metas: u32, reads: u32, props: u32) -> bool {
    (1..=0x100000).contains(&metas) && reads <= MAX_DUMP && props <= 1024
}
// struct hw_meta is a little-endian { u16 offset, u16 engine }.
pub fn read_address(meta: u32) -> Option<u32> {
    if meta & 0xf003 != 0 {
        return None;
    }
    unit((meta >> 16) as u16)?.checked_add(meta & 0xffff)
}
pub fn thread(off: u16) -> Option<u32> {
    match off {
        0x208 => Some(0),
        0x220..=0x2ec if (off - 0x220).is_multiple_of(12) => Some(1 + (off as u32 - 0x220) / 12),
        _ => None,
    }
}
pub fn dma(e: u16, o: u16) -> bool {
    match e {
        1..=4 => matches!(
            o,
            0x40 | 0x48
                | 0x50
                | 0x100
                | 0x108
                | 0x110
                | 0xf00
                | 0xf08
                | 0xf10
                | 0xf20
                | 0xf28
                | 0xf30..=0xf3c
        ),
        17..=20 => matches!(o, 0x28 | 0xf00 | 0xf04 | 0xf08 | 0xf34..=0xf3c),
        32 | 33 => {
            matches!(o, 0x7c0 | 0x500 | 0x804) || ((0x900..=0xcc0).contains(&o) && o & 63 == 0)
        }
        35 | 39 => true,
        36 | 40 => thread(o).is_some(),
        37 | 41 => matches!(o, 0xae8 | 0xbe8),
        _ => false,
    }
}
pub fn event(id: u16) -> bool {
    matches!(id,0..=11|14..=17|19..=30|33..=36|43..=61|66..=117)
}
pub fn valid(op: &Op) -> bool {
    let (e, o) = (op.engine, op.off);
    match op.code {
        3 | 4 => return event(o),
        5 => return event(o) || matches!(o, 665 | 666),
        6 | 7 => return matches!(o, 665 | 666),
        14 => return true,
        0..=2 | 8 | 9 => (),
        _ => return false,
    }
    if unit(e).is_none() || o >= 4096 || o & 3 != 0 {
        return false;
    }
    if op.code == 1 || op.code == 2 {
        return true;
    }
    if op.code == 0 && op.mask == 0 {
        return false;
    }
    if op.code == 8 && (!dma(e, o) || o >= 0xf30) {
        return false;
    }
    if op.code == 9 && (dma(e, o) || read_address(op.value).is_none()) {
        return false;
    }
    match e {
        0 => matches!(o,0x920..=0x92c|0xf10..=0xf7c),
        31 => {
            (0x20..0x120).contains(&o)
                && matches!(o & 31, 0 | 12 | 16 | 20)
                && (o & 31 != 0 || op.value & op.mask <= 1)
        }
        34 | 38 => matches!(o,0x40..=0xfc|0x200..=0x2fc),
        35 | 39 => o == 4 || (o >= 0x200 && o & 15 == 0),
        _ => true,
    }
}

/// Non-owning FIFO cursor. A failed copy-out must not advance the head.
#[derive(Default)]
pub struct Ring {
    head: usize,
    count: usize,
}
impl Ring {
    pub fn tail(&self, capacity: usize) -> Option<usize> {
        if self.count >= capacity {
            None
        } else {
            Some(self.head.checked_add(self.count)? % capacity)
        }
    }
    pub fn commit(&mut self) {
        self.count = self.count.saturating_add(1)
    }
    pub fn front(&self) -> Option<usize> {
        (self.count != 0).then_some(self.head)
    }
    pub fn pop(&mut self, capacity: usize) {
        if self.count != 0 && capacity != 0 {
            self.count -= 1;
            self.head = self.head.wrapping_add(1) % capacity
        }
    }
}
#[derive(Default)]
struct Path {
    base: [u32; 3],
    offset: [u32; 3],
    stride: [u32; 3],
    ctrl: u32,
    target: u32,
}
#[derive(Default)]
pub struct Validate {
    rd: [Path; 4],
    wr: [Path; 4],
    cq: [u32; 2],
    mfb: u32,
}
impl Validate {
    pub fn write(
        &mut self,
        op: &Op,
        mut span: impl FnMut(u32, u64) -> Result<(), i32>,
    ) -> Result<(), i32> {
        const RANGE: i32 = -34;
        if !valid(op) || op.code != 0 {
            return Err(-22);
        }
        let (e, o, m) = (op.engine, op.off, op.mask);
        let v = op.value & m;
        let update = |old: &mut u32| *old = (*old & !m) | v;
        if dma(e, o) {
            if e <= 20 && o >= 0xf30 {
                return if v == 0 { Ok(()) } else { Err(RANGE) };
            }
            if m != u32::MAX && (!matches!(e, 32 | 33) || m & 0xfffffff0 != 0xfffffff0) {
                return Err(RANGE);
            }
            if matches!(e, 1..=4) && matches!(o, 0x100 | 0x108 | 0x110) {
                let base = self.rd[e as usize - 1].base[((o - 0x100) / 8) as usize];
                if v != 0 {
                    span(base, v.checked_sub(base).ok_or(RANGE)?.max(1) as u64)?
                }
                return Ok(());
            }
            let need = match e {
                32 | 33 => {
                    if matches!(o, 0x500 | 0x7c0 | 0x804) {
                        32
                    } else {
                        16
                    }
                }
                36 | 40 => 256,
                35 | 39 if o == 4 => 256,
                1..=4 if matches!(o, 0xf20 | 0xf28) => 4,
                _ => 1,
            };
            if v != 0 {
                span(v, need)?
            }
        }
        match e {
            1..=4 => {
                let p = &mut self.rd[e as usize - 1];
                match o {
                    0x40 | 0x48 | 0x50 | 0xf00 | 0xf08 | 0xf10 => {
                        *p.base.get_mut(((o & 31) / 8) as usize).ok_or(RANGE)? = v
                    }
                    0 if v & 1 != 0 && p.base[0] == 0 => return Err(RANGE),
                    _ => (),
                }
            }
            17..=20 => {
                let p = &mut self.wr[e as usize - 17];
                match o {
                    0x28 | 0xf00 => p.base[0] = v,
                    0xf04 => p.base[1] = v,
                    0xf08 => p.base[2] = v,
                    0 => update(&mut p.ctrl),
                    0x24 => update(&mut p.target),
                    0x2c => update(&mut p.offset[0]),
                    0x38 => update(&mut p.offset[1]),
                    0x68 => update(&mut p.offset[2]),
                    0x30 => update(&mut p.stride[0]),
                    0x3c => update(&mut p.stride[1]),
                    0x6c => update(&mut p.stride[2]),
                    0x7c if v & 1 != 0 => {
                        if p.base[0] == 0 {
                            return Err(RANGE);
                        }
                        for i in 0..3 {
                            if p.base[i] == 0 {
                                continue;
                            }
                            let (w, h) = (p.target & 0x1fff, (p.target >> 16) & 0x1fff);
                            let mut len = 1;
                            if p.ctrl & 0xf700001f == 12 && w > 0 && h > 0 {
                                let rows = if i == 0 { h } else { h / 2 };
                                len = rows.saturating_sub(1) as u64 * (p.stride[i] & 65535) as u64
                                    + w as u64
                            }
                            span(p.base[i], p.offset[i] as u64 + len)?
                        }
                    }
                    _ => (),
                }
            }
            32 | 33 => {
                let bit = 1 << (e - 32);
                let cq = if e == 32 { 0x7c0 } else { 0x500 };
                if o == cq {
                    self.mfb = (self.mfb & !bit) | if v != 0 { bit } else { 0 }
                }
                if o == cq + 12 && v & 1 != 0 && self.mfb & bit == 0 {
                    return Err(RANGE);
                }
            }
            36 | 40 => {
                let cq = &mut self.cq[(e == 40) as usize];
                if let Some(t) = thread(o) {
                    if v == 0 {
                        *cq &= !1u32.wrapping_shl(t)
                    } else {
                        *cq |= 1u32.wrapping_shl(t)
                    }
                }
                if o == 0 && v & !*cq != 0 {
                    return Err(RANGE);
                }
            }
            _ => (),
        }
        Ok(())
    }
}
pub const MSS: usize = 0;
pub const MSF: usize = 1;
pub const ROLL: usize = 2;
// Frame strides in u32s, including the aligned u64 qos at the end of MSS/MSF.
pub const STRIDE: [usize; 3] = [580, 388, 42];
pub const DEPTH: [usize; 3] = [32, 32, 4];
pub const MAX: [usize; 3] = [32, 32, 6];
pub fn validate_mfb(
    e: usize,
    w: &[u32],
    mut span: impl FnMut(u32, u64) -> Result<(), i32>,
) -> Result<(), i32> {
    const INVALID: i32 = -22;
    const RANGE: i32 = -34;
    if e > 1 || w.len() != STRIDE[e] {
        return Err(INVALID);
    }
    let tiles = w[STRIDE[e] - 3] as usize;
    if !(1..=64).contains(&tiles) {
        return Err(INVALID);
    }
    for t in 0..tiles {
        let input = *w.get(64 + t).ok_or(INVALID)?;
        let output = *w.get(193 + t).ok_or(INVALID)?;
        if input == 0 {
            return Err(RANGE);
        }
        span(input, 16)?;
        if output != 0 {
            span(output, 16)?
        }
        if e == MSS && *w.get(513 + t).ok_or(-22)? == 1 {
            for &addr in w.get(257 + t * 4..261 + t * 4).ok_or(INVALID)? {
                if addr != 0 {
                    span(addr, 1)?;
                }
            }
        }
    }
    Ok(())
}
pub fn validate_rsc(
    w: &mut [u32],
    mut resolve: impl FnMut(i32, u32, u32, u64) -> Result<u32, i32>,
) -> Result<(), i32> {
    const INVALID: i32 = -22;
    const RANGE: i32 = -34;
    if w.len() != STRIDE[ROLL] {
        return Err(INVALID);
    }
    let width = w[1] & 511;
    let rows = ((w[1] >> 16) & 511) + 1;
    if width == 0 || rows < 2 {
        return Err(INVALID);
    }
    for i in [2, 6, 10, 14, 17, 20, 24] {
        let [base, fd, offset, stride] = w
            .get_mut(i..)
            .and_then(|s| s.first_chunk_mut::<4>())
            .ok_or(INVALID)?;
        if *base == 0 && (*fd as i32) <= 0 {
            if matches!(i, 2 | 6 | 20) {
                return Err(RANGE);
            }
            continue;
        }
        let len = if i == 14 || i == 17 {
            16
        } else {
            let stride = *stride as u64;
            if i < 10 && stride < width as u64 {
                return Err(RANGE);
            }
            (stride
                * if i < 10 {
                    rows as u64
                } else {
                    (rows / 2) as u64
                })
            .max(16)
        };
        *base = resolve(*fd as i32, *offset, *base, len)?;
        if *base == 0 {
            return Err(RANGE);
        }
    }
    Ok(())
}

/// Ordered access to one mapped image engine. Poll deadlines are microseconds.
pub trait ImageIo {
    fn read(&self, offset: usize) -> Result<u32, i32>;
    fn write(&self, offset: usize, value: u32) -> Result<(), i32>;
    fn poll(&self, offset: usize, mask: u32, want: u32, us: u64) -> Result<(), i32>;
}
pub fn load_defaults(r: &impl ImageIo) -> Result<(), i32> {
    if r.read(0x1000)? != 0 {
        return Err(-16);
    }
    for &(off, v) in &tables::DEFAULTS {
        r.write(off, v)?;
    }
    Ok(())
}
pub fn reset_rsc(r: &impl ImageIo) -> Result<(), i32> {
    r.write(0, 1)?;
    r.poll(0, 2, 2, 5000)?;
    for v in [0x11, 0x10, 0] {
        r.write(0, v)?;
    }
    r.write(4, 0)?;
    r.poll(0, 0x11, 0, 5000)
}
pub fn reset_source(r: &impl ImageIo, sv: bool) -> Result<(), i32> {
    let (ctl, tg, ack) = if sv {
        (0x20, 0x130, 3)
    } else {
        (0x7c, 0x1f00, 2)
    };

    let vf = r.read(tg + 4)?;
    if vf & 1 != 0 {
        r.write(tg + 4, vf & !1)?;
        r.poll(tg + 0x3c, 0x3e00, 0, 256000)?
    }
    r.write(ctl, 0)?;
    r.read(ctl)?;
    r.write(ctl, 1)?;
    let rc = r.poll(ctl, ack, ack, 5000);
    if rc.is_ok() {
        r.write(ctl, 4)?;
        r.read(ctl)?;
    }
    r.write(ctl, 0)?;
    rc?;
    r.poll(ctl, 5, 0, 5000)
}
pub fn start_rsc(r: &impl ImageIo, w: &[u32]) -> Result<(), i32> {
    if w.len() != STRIDE[ROLL] {
        return Err(-22);
    }
    r.write(0x10, 1)?;
    for (i, o) in [
        (0, 0x18),
        (1, 0x1c),
        (14, 0xb4),
        (17, 0xb8),
        (2, 0x9c),
        (6, 0xa4),
        (5, 0xa0),
        (9, 0xa8),
        (10, 0xac),
        (13, 0xb0),
        (20, 0xbc),
        (23, 0xc0),
        (24, 0xc4),
        (27, 0xc8),
    ] {
        r.write(o, *w.get(i).ok_or(-22)?)?;
    }
    for (i, o) in [
        0x28, 0x2c, 0x34, 0x60, 0x64, 0x6c, 0x70, 0x74, 0x78, 0x7c, 0x88, 0x8c, 0x90,
    ]
    .into_iter()
    .enumerate()
    {
        r.write(o, w[28 + i])?;
    }
    r.write(8, 0x1111)?;
    r.write(4, 1)?;

    Ok(())
}
pub fn execute_mfb(r: &impl ImageIo, e: usize, w: &[u32]) -> Result<(), i32> {
    if e > MSF || w.len() != STRIDE[e] || !(1..=64).contains(&w[STRIDE[e] - 3]) {
        return Err(-22);
    }
    let (cq, num) = if e == MSS {
        (0x500, 0x600)
    } else {
        (0x7c0, 0x7f0)
    };
    r.write(num + 4, w[192])?;
    for t in 0..w[STRIDE[e] - 3] as usize {
        if r.read(cq + 8)? & 1 != 0 {
            r.write(cq + 8, 1)?;
        }
        r.write(cq + 4, w[t])?;
        r.write(cq, w[64 + t])?;
        r.write(num, w[128 + t])?;
        r.write(0x804, *w.get(193 + t).ok_or(-22)?)?;
        if e == MSS && *w.get(513 + t).ok_or(-22)? == 1 {
            for (i, off) in [0xa00, 0xa40, 0x900, 0x940].into_iter().enumerate() {
                r.write(off, *w.get(257 + 4 * t + i).ok_or(-22)?)?;
            }
        }
        r.write(cq + 12, 1)?;
        r.poll(cq + 8, 1, 1, 500000)?;
        r.write(cq + 8, 1)?;
    }
    Ok(())
}

// P2 waiters consume the matching package only on completion. The explicit
// zero discriminant permits static, in-place initialization under IrqLock.
#[repr(u8)]
#[derive(Clone, Copy)]
pub enum Package {
    Empty = 0,
    Ready([u32; 5], core::num::NonZeroU32),
    Running([u32; 5], core::num::NonZeroU32),
    Done([u32; 5], Result<(), i32>),
}
pub fn package_wait(slots: &mut [Package], op: u32, key: [u32; 5]) -> Option<Result<(), i32>> {
    for slot in slots {
        match *slot {
            Package::Ready(k, n) if k == key && op == 1 => {
                *slot = Package::Running(k, n);
                return Some(Ok(()));
            }
            Package::Done(k, rc) if k == key && op == 4 => {
                *slot = Package::Empty;
                return Some(rc);
            }
            _ => (),
        }
    }
    None
}
pub fn package_update(
    slots: &mut [Package],
    op: u32,
    key: [u32; 5],
    frames: u32,
) -> Result<(), i32> {
    use core::num::NonZeroU32;
    match op {
        0 => {
            let slot = slots
                .iter_mut()
                .find(|s| matches!(s, Package::Empty))
                .ok_or(-11)?;
            *slot = Package::Ready(key, NonZeroU32::new(frames).unwrap_or(NonZeroU32::MIN));
        }
        2 | 3 => {
            for slot in slots {
                if let Package::Ready(k, n) | Package::Running(k, n) = *slot {
                    if k != key {
                        continue;
                    }
                    *slot = if op == 3 {
                        Package::Done(k, Err(-5))
                    } else if let Some(left) = NonZeroU32::new(n.get() - 1) {
                        Package::Ready(k, left)
                    } else {
                        Package::Done(k, Ok(()))
                    };
                    return Ok(());
                }
            }
            return Err(-2);
        }
        5 => (),
        6 => slots.fill(Package::Empty),
        _ => return Err(-22),
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn mdp_idle_grace_restarts_after_resubmit() {
        use MdpIdle::{Deactivate, DelayMs, Keep};
        assert_eq!(mdp_idle(true, 0, false, Some(0)), DelayMs(100));
        assert_eq!(mdp_idle(true, 1, false, Some(100_000_000)), Keep);
        // A stale callback sees the age of the latest completion.
        assert_eq!(mdp_idle(true, 0, false, Some(2_500_000)), DelayMs(98));
        assert_eq!(mdp_idle(true, 0, false, Some(99_999_999)), DelayMs(1));
        assert_eq!(mdp_idle(true, 0, false, Some(100_000_000)), Deactivate);
        assert_eq!(mdp_idle(false, 0, false, Some(100_000_000)), Keep);
    }

    #[test]
    fn mdp_close_and_suspend_only_release_idle_healthy_votes() {
        use MdpIdle::{Deactivate, Keep};
        assert_eq!(mdp_idle(true, 0, false, None), Deactivate);
        assert_eq!(mdp_idle(false, 0, false, None), Keep);
        assert_eq!(mdp_idle(true, 1, false, None), Keep);
        assert_eq!(mdp_idle(true, 0, true, None), Keep);
        assert_eq!(mdp_idle(true, 0, true, Some(0)), Keep);
    }

    #[test]
    fn ioctl_encodings() {
        for (node, cmd, nr, len) in [
            (ISP, 0x40386b03, 3, 56),
            (ISP, 0x80246b0e, 14, 36),
            (ISP, 0x40686b1b, 27, 104),
            (DIP, 0xc018440e, 14, 24),
            (MFB, 0xc0186d0f, 15, 24),
            (RSC, 0xc0107209, 9, 16),
            (MDP, 0x41507814, 20, 336),
            (MDP, 0x80307815, 21, 48),
            (MDP, 0x5790780b, 11, 6032),
            (ION, 0xc0204900, 0, 32),
            (SENINF, 0xc0187328, 40, 24),
            (SENINF, 0xc00c733c, 60, 12),
            (SENINF, 0xc02c7364, 100, 44),
            (SENINF, 0xc0047369, 105, 4),
        ] {
            assert_eq!(decode(node, cmd), Some((nr, len)));
            assert_eq!(decode(node, cmd ^ 0x40000000), None);
            assert_eq!(decode(node, cmd ^ 0x10000), None);
            assert_eq!(decode((node + 1) % 7, cmd), None);
        }
    }

    #[test]
    fn compat_pointer_sizes() {
        for (node, cmd) in [
            (ISP, 0xc0086b01),
            (ISP, 0xc0186b05),
            (DIP, 0xc010440e),
            (MFB, 0xc00c6d0e),
            (RSC, 0xc008720c),
            (ION, 0xc0084906),
            (ION, 0xc0144900),
        ] {
            assert!(decode(node, cmd).is_some())
        }
        assert_eq!(decode(ION, 0xc0044903), None);
        assert_eq!(decode(7, 0), None);
    }

    #[test]
    fn multi_raw_and_dip_diagnostics() {
        assert_eq!(decode(ISP, 0x40106b1d), Some((29, 16)));
        assert_eq!(decode(ISP, 0x40086b1d), Some((29, 8)));
        assert_eq!(raw_order(0, 1, 1), Some(&[1, 0][..]));
        assert_eq!(raw_order(1, 1, 2), Some(&[2, 1][..]));
        assert_eq!(raw_order(0, 2, 1), Some(&[2, 1, 0][..]));
        assert_eq!(raw_order(0, 0, 1), None);
        assert_eq!(decode(DIP, 0xc018440c), Some((12, 24)));
        assert_eq!(decode(DIP, 0xc00c440c), Some((12, 12)));
        assert_eq!(decode(DIP, 0xc014440d), Some((13, 20)));
    }

    #[test]
    fn seninf_windows_and_clocks() {
        assert_eq!(core::mem::size_of_val(&SEN_RANGES), 24);
        assert_eq!(SEN_RANGES[2], [u32::MAX, 0]);
        for (pfn, len) in [(0x1a004, 0xa000), (0x11c80, 0x10000)] {
            assert!(mmap_window(SENINF, pfn, len));
            assert!(!mmap_window(SENINF, pfn + 1, len));
            assert!(!mmap_window(SENINF, pfn, len - 4096));
            assert!(!mmap_window(SENINF, pfn, len + 4096));
            assert!(!mmap_window(ISP, pfn, len));
        }
        assert!(!mmap_window(SENINF, 0xfffff, 0));
        assert!(!mmap_window(SENINF, 0x1a030, 4096));
        for (slot, tg) in [0, 4, 3, 2].into_iter().enumerate() {
            for on in [0, 1] {
                assert_eq!(
                    sen_mclk([0xffffff00 | on, 24, 0xffffff00 | tg]),
                    Some((slot as u32, on == 1, 24_000_000))
                );
            }
        }
        assert_eq!(sen_mclk([2, 24, 0]), None);
        assert_eq!(sen_mclk([1, 26, 0]), None);
        assert_eq!(sen_mclk([1, 24, 1]), None);
        assert_eq!(decode(SENINF, 0xc0047368), None);
    }

    #[test]
    fn bank_mmap_bounds() {
        assert!(mmap_window(ISP, 0x1a030, 4096));
        assert!(mmap_window(ISP, 0x1a030, 32768));
        assert!(mmap_window(DIP, 0x15821, 49152));
        assert!(!mmap_window(ISP, 0x1a030, 36864));
        assert!(!mmap_window(ISP, 0x1a031, 4096));
        assert!(!mmap_window(DIP, 0x15821, 0));
        assert!(!mmap_window(MFB, 0x15012, 4096));
        assert!(!mmap_window(RSC, 0x1b003, 4096));
    }

    #[test]
    fn register_banks() {
        assert_eq!(window(ISP, 4), Some((0x1a038000, 32768)));
        assert_eq!(window(ISP, 9), Some((0x1a070000, 32768)));
        assert_eq!(window(ISP, 17), Some((0x1a097000, 4096)));
        assert_eq!(window(DIP, 5), Some((0x15821000, 49152)));
        assert_eq!(window(RSC, 0), Some((0x1b003000, 4096)));
        for n in [0, 3, 18, u32::MAX] {
            assert_eq!(window(ISP, n), None)
        }
    }

    #[test]
    fn dma_ports_are_not_interchangeable() {
        for (port, index) in [
            (416, 0),
            (512, 1),
            (592, 2),
            (544, 3),
            (448, 4),
            (288, 5),
            (313, 5),
            (352, 6),
            (704, 7),
            (452, 7),
            (736, 8),
            (426, 8),
            (645, 9),
            (64, 10),
            (99, 11),
        ] {
            assert_eq!(endpoint(port), Some(index))
        }
        for port in [68, 303, 304, 305, 314, 367, 427, 454, 646, u32::MAX] {
            assert_eq!(endpoint(port), None)
        }
    }

    #[test]
    fn codec_dma_isolated_from_image_ports() {
        for port in [0, 128, 191, 224, 287] {
            assert_eq!(endpoint(port), Some(VCU));
        }
        for port in [1, 127, 192, 223] {
            assert_eq!(endpoint(port), None);
        }
        assert_eq!(endpoint(64), Some(10));
        assert_eq!(endpoint(66), Some(10));
        assert_eq!(endpoint(288), Some(5));
        assert!(aperture(VCU, 0x100000000, 4096));
        assert!(aperture(VCU, 0x1ff7ff000, 4096));
        assert!(!aperture(VCU, 0x1ff7ff000, 8192));
        assert!(!aperture(VCU, 0x200000000, 4096));
        assert!(!aperture(0, 0x100000000, 4096));
        assert_eq!(limits(VCU + 1), None);
    }

    #[test]
    fn dma_holes_and_wraparound() {
        assert!(aperture(0, 0x200000000, 4096));
        assert!(aperture(9, 0x2ff7ff000, 4096));
        assert!(aperture(8, 0x240000000, 0x4000000));
        assert!(aperture(7, 0x244000000, 0x4000000));
        assert!(!aperture(8, 0x244000000, 4096));
        for (start, len) in [
            (0x240000000, 4096),
            (0x23ffff000, 8192),
            (0x2ff800000, 4096),
            (0x200000001, 4096),
            (0x200000000, 0),
            (u64::MAX - 4095, 4096),
        ] {
            assert!(!aperture(1, start, len))
        }
    }

    fn op(code: u8, engine: u16, off: u16) -> Op {
        Op {
            code,
            engine,
            off,
            mask: u32::MAX,
            ..Op::default()
        }
    }

    #[test]
    fn stock_mdp_limits_and_hw_meta() {
        assert_eq!(SLOT_COUNT, 4096);
        assert!(submit_size(0x100000, 4096, 1024));
        assert!(submit_size(8193, 0, 0));
        for (m, r, p) in [(0, 0, 0), (0x100001, 0, 0), (1, 4097, 0), (1, 0, 1025)] {
            assert!(!submit_size(m, r, p));
        }
        assert_eq!(read_address(0x00280004), Some(0x15822004));
        assert_eq!(read_address(0x00010ffc), Some(0x1f006ffc));
        for bad in [0x002a0000, 0x00011000, 0x00010002, u32::MAX] {
            assert_eq!(read_address(bad), None);
        }
    }

    #[test]
    fn routing_and_register_validation() {
        assert!(valid(&op(0, 0, 0xf10)));
        assert!(valid(&op(0, 31, 0x20)));
        assert!(!valid(&op(0, 0, 0x100)));
        assert!(!valid(&op(0, 34, 0)));
        assert!(!valid(&op(0, 31, 0x120)));
        assert!(!valid(&op(2, 42, 0)));
        assert!(!valid(&op(1, 3, 0x1000)));
        assert!(!valid(&op(0, 3, 7)));
        assert!(!valid(&op(13, 0, 0)));
        assert!(!valid(&Op {
            mask: 0,
            ..op(0, 3, 0)
        }));
        assert_eq!(unit(36), Some(0x15022000));
        assert_eq!(unit(41), Some(0x15828000));
    }

    #[test]
    fn indirect_writes_cannot_replace_dma_resolution() {
        for (e, o) in [
            (1, 0xf00),
            (4, 0xf28),
            (17, 0xf08),
            (33, 0x500),
            (36, 0x208),
            (40, 0x2ec),
        ] {
            assert!(valid(&op(8, e, o)));
            assert!(!valid(&op(9, e, o)));
        }
        assert!(!valid(&op(8, 1, 0xf30)));
        assert!(!valid(&op(8, 1, 0x20)));
        assert_eq!(thread(0x220), Some(1));
        assert_eq!(thread(0x2ec), Some(18));
        assert_eq!(thread(0x224), None);
    }

    #[test]
    fn event_translation() {
        for id in [0, 11, 33, 61, 70, 117] {
            assert!(valid(&op(3, 0, id)))
        }
        for id in [12, 18, 62, 665, 1023, u16::MAX] {
            assert!(!valid(&op(3, 0, id)))
        }
        assert!(valid(&op(7, 0, 665)));
        assert!(!valid(&op(6, 0, 667)));
        assert_eq!(tables::DATA[0], 256);
        assert_eq!(tables::DATA[665], 665);
    }

    #[test]
    fn paired_tables() {
        let mut crc = u32::MAX;
        for byte in tables::DATA.iter().flat_map(|x| x.to_le_bytes()) {
            crc ^= byte as u32;
            for _ in 0..8 {
                crc = (crc >> 1) ^ (0xedb88320 & 0u32.wrapping_sub(crc & 1));
            }
        }
        assert_eq!(!crc, 0xd14db542);
        assert_eq!(tables::DEFAULTS.len(), 142);
        assert!(tables::DEFAULTS
            .iter()
            .all(|&(o, _)| o % 4 == 0 && o != 0x1000 && o < 0xc000));
    }

    #[test]
    fn full_ring_rollback_and_wrap() {
        for cap in [4, 32] {
            let mut q = Ring::default();
            assert_eq!(q.front(), None);
            for i in 0..cap {
                assert_eq!(q.tail(cap), Some(i));
                assert_eq!(q.tail(cap), Some(i)); // failed copy-in, no commit
                q.commit();
            }
            for i in 0..cap * 3 {
                assert_eq!(q.tail(cap), None);
                assert_eq!(q.front(), Some(i % cap));
                assert_eq!(q.front(), Some(i % cap)); // failed copy-out, no pop
                q.pop(cap);
                assert_eq!(q.tail(cap), Some(i % cap));
                q.commit();
            }
            for _ in 0..cap {
                q.pop(cap)
            }
            assert_eq!(q.front(), None);
            assert_eq!(q.tail(cap), Some(0));
        }
    }

    use core::cell::{Cell, RefCell};
    use std::vec::Vec;
    struct Board {
        spm: RefCell<[u32; 1024]>,
        infra: RefCell<[u32; 1024]>,
        sources: Cell<bool>,
        clocks: RefCell<[u32; 8]>,
        writes: RefCell<Vec<(Bank, usize, u32)>>,
        fail: Cell<Option<(Bank, usize)>>,
    }
    impl Board {
        fn new(on: u32) -> Self {
            let mut spm = [0; 1024];
            for reg in STATUS {
                spm[reg / 4] = PARENTS | on;
            }
            for island in DOWN {
                spm[island.ctl / 4] = if on & island.status != 0 { ON } else { OFF };
            }
            spm[0x350 / 4] = ON;
            spm[0x34c / 4] = ON;
            Self {
                spm: RefCell::new(spm),
                infra: RefCell::new([0; 1024]),
                sources: Cell::new(false),
                clocks: RefCell::new([u32::MAX; 8]),
                writes: RefCell::new(Vec::new()),
                fail: Cell::new(None),
            }
        }
    }
    impl Fabric for Board {
        fn enable_sources(&self) -> HwResult {
            if self.sources.replace(true) {
                return Err(HwError::Busy);
            }
            Ok(())
        }
        fn disable_sources(&self) {
            assert!(self.sources.replace(false));
        }
        fn read(&self, bank: Bank, o: usize) -> u32 {
            match bank {
                Bank::Spm => self.spm.borrow()[o / 4],
                Bank::Infra => self.infra.borrow()[o / 4],
                Bank::Gate(i) => self.clocks.borrow()[i],
                Bank::Engine(_) => panic!("unexpected DMA access"),
            }
        }
        fn write(&self, bank: Bank, o: usize, v: u32) {
            self.writes.borrow_mut().push((bank, o, v));
            match bank {
                Bank::Spm => {
                    let bit = DOWN.iter().find(|d| d.ctl == o).unwrap().status;
                    let mut spm = self.spm.borrow_mut();
                    spm[o / 4] = (v & !4096) | ((v & 256) << 4);
                    for r in STATUS {
                        match v & 12 {
                            0 => spm[r / 4] &= !bit,
                            12 => spm[r / 4] |= bit,
                            _ => (),
                        }
                    }
                }
                Bank::Infra => {
                    let (sta, set, ack) = match o {
                        0x714 | 0x718 => (0x710, 0x714, 0x724),
                        0x2d4 | 0x2d8 => (0x2d0, 0x2d4, 0x2ec),
                        0x2a8 | 0x2ac => (0x250, 0x2a8, 0x258),
                        0xdcc | 0xdd0 => (0xdc8, 0xdcc, 0xdd8),
                        _ => panic!("unexpected fence"),
                    };
                    let mut infra = self.infra.borrow_mut();
                    if o == set {
                        infra[sta / 4] |= v;
                    } else {
                        infra[sta / 4] &= !v;
                    }
                    infra[ack / 4] = infra[sta / 4];
                }
                Bank::Gate(i) => match o {
                    4 => self.clocks.borrow_mut()[i] |= v,
                    8 => self.clocks.borrow_mut()[i] &= !v,
                    _ => panic!("invalid gate"),
                },
                Bank::Engine(_) => panic!("unexpected DMA access"),
            }
        }
        fn poll(&self, bank: Bank, o: usize, mask: u32, want: u32, _: u64) -> HwResult {
            if self.fail.get() == Some((bank, o)) || self.read(bank, o) & mask != want {
                Err(HwError::Timeout)
            } else {
                Ok(())
            }
        }
    }
    #[test]
    fn codec_dma_needs_both_parents_but_no_camera_islands() {
        let io = Board::new(0);
        assert_eq!(codec_ready(&io, false, false), Ok(()));
        io.spm.borrow_mut()[0x350 / 4] = OFF;
        assert_eq!(codec_ready(&io, false, false), Err(HOST_DOWN));
        assert_eq!(codec_ready(&io, false, true), Err(HwError::Again));
        assert_eq!(codec_ready(&io, true, true), Err(HwError::Io));
        io.spm.borrow_mut()[0x350 / 4] = ON;
        io.spm.borrow_mut()[STATUS[1] / 4] &= !(1 << 19);
        assert_eq!(codec_ready(&io, false, false), Err(HOST_DOWN));
        io.spm.borrow_mut()[STATUS[1] / 4] |= 1 << 19;
        assert_eq!(codec_ready(&io, false, false), Ok(()));
        assert!(io.writes.borrow().is_empty());
    }

    #[test]
    fn first_suspend_drains_last_close_but_never_forces_a_vote() {
        let io = Board::new(0);
        let mut p = Power::default();
        p.get(&io).unwrap();
        p.retain_last().unwrap();
        let held = Cell::new(true);
        drain_suspend(
            || {
                p.prepare(
                    &io,
                    Users {
                        clocks: held.get(),
                        ..Users::default()
                    },
                )
                .map_err(|e| e.to_errno())
            },
            || held.set(false),
        )
        .unwrap();
        assert!(p.prepared());
        assert!(status(&io, ALL, 0));
        let mut waits = 0;
        assert_eq!(drain_suspend(|| Err(-16), || waits += 1), Err(-16));
        assert_eq!(waits, 25);
        assert_eq!(drain_suspend(|| Err(-5), || panic!()), Err(-5));
    }

    #[test]
    fn suspend_prepare_tears_down_idle_handoff_before_display() {
        let io = Board::new(ALL);
        let mut p = Power::default();
        p.prepare(&io, Users::default()).unwrap();
        assert!(p.prepared());
        for r in STATUS {
            assert_eq!(io.read(Bank::Spm, r), PARENTS);
        }
        for d in DOWN {
            assert_eq!(io.read(Bank::Spm, d.ctl), OFF);
        }
        let writes = io.writes.borrow();
        let order: Vec<_> = writes
            .iter()
            .filter_map(|&(bank, o, v)| (bank == Bank::Spm && v == OFF).then_some(o))
            .collect();
        assert_eq!(order, [0x330, 0x334, 0x338, 0x360, 0x364, 0x368, 0x35c]);
        let fences: Vec<_> = writes
            .iter()
            .filter_map(|&(bank, o, v)| (bank == Bank::Infra).then_some((o, v)))
            .collect();
        assert_eq!(
            &fences[..4],
            &[
                (0xdcc, 256),
                (0xdcc, 512),
                (0x2d4, 1 << 14),
                (0x2d4, 1 << 15)
            ]
        );
        assert_eq!(
            &fences[12..],
            &[(0x714, 2), (0x2d4, 0x15), (0x2a8, 1 << 22), (0x2d4, 0x2a)]
        );
        assert_eq!(p.get(&io), Err(HwError::Again));
    }
    #[test]
    fn source_votes_follow_sessions_and_idle_handoff() {
        let io = Board::new(CAM_MAIN);
        let mut power = Power::default();
        io.sources.set(true);
        assert_eq!(power.get(&io), Err(HwError::Busy));
        assert!(io.writes.borrow().is_empty());
        io.sources.set(false);
        power.get(&io).unwrap();
        power.get(&io).unwrap();
        power.put(&io).unwrap();
        power.retain_last().unwrap();
        assert!(io.sources.get());
        power.get(&io).unwrap();
        power.put(&io).unwrap();
        assert!(!io.sources.get());
        assert!(status(&io, ALL, CAM_MAIN));
        power.prepare(&io, Users::default()).unwrap();
        assert!(!io.sources.get());
        assert!(status(&io, ALL, 0));
    }
    #[test]
    fn suspend_guards_all_users_and_power_leases() {
        let io = Board::new(CAM_MAIN);
        let mut p = Power::default();
        for users in [
            Users {
                camera: true,
                ..Users::default()
            },
            Users {
                sensor: true,
                ..Users::default()
            },
            Users {
                ccu: true,
                ..Users::default()
            },
            Users {
                clocks: true,
                ..Users::default()
            },
        ] {
            assert_eq!(p.prepare(&io, users), Err(HwError::Busy));
        }
        assert!(io.writes.borrow().is_empty());
        p.get(&io).unwrap();
        p.get(&io).unwrap();
        p.put(&io).unwrap();
        assert!(p.last());
        assert_eq!(p.prepare(&io, Users::default()), Err(HwError::Busy));
        assert!(status(&io, ALL, ALL));
        p.put(&io).unwrap();
        assert!(status(&io, ALL, CAM_MAIN));
        p.prepare(&io, Users::default()).unwrap();
        assert!(status(&io, ALL, 0));
    }
    #[test]
    fn post_suspend_waits_for_dis_and_reconciles_shared_protection() {
        let io = Board::new(ALL);
        let mut p = Power::default();
        p.prepare(&io, Users::default()).unwrap();
        io.writes.borrow_mut().clear();
        io.spm.borrow_mut()[0x170 / 4] &= !DIS;
        p.post_suspend(&io).unwrap();
        assert_eq!(p.get(&io), Err(HOST_DOWN));
        p.prepare(&io, Users::default()).unwrap();
        p.post_suspend(&io).unwrap();
        io.spm.borrow_mut()[0x170 / 4] |= DIS;
        io.spm.borrow_mut()[0x350 / 4] = OFF;
        assert_eq!(p.get(&io), Err(HOST_DOWN));
        io.spm.borrow_mut()[0x350 / 4] = ON;
        io.infra.borrow_mut()[0x2d0 / 4] |= 1 << 10;
        assert_eq!(p.get(&io), Err(HOST_DOWN));
        io.infra.borrow_mut()[0x2d0 / 4] &= !((1 << 10) | (1 << 20));
        assert_eq!(p.get(&io), Err(HOST_DOWN));
        assert!(io.writes.borrow().is_empty());
        io.infra.borrow_mut()[0x2d0 / 4] &= !0x33c000;
        p.get(&io).unwrap();
        assert!(seninf_live(&io));
        assert!(check_live(&io, true).is_ok());
        assert_eq!(Isolation::sample(&io).mm, 0);
        assert!(!io
            .writes
            .borrow()
            .iter()
            .any(|&(bank, o, _)| bank == Bank::Infra && o == 0x2d4));
        p.put(&io).unwrap();
        assert!(status(&io, ALL, 0));
    }
    #[test]
    fn post_suspend_is_lazy_and_repeatable() {
        let io = Board::new(0);
        let mut p = Power::default();
        for _ in 0..2 {
            p.prepare(&io, Users::default()).unwrap();
            p.post_suspend(&io).unwrap();
        }
        assert!(io.writes.borrow().is_empty());
        p.get(&io).unwrap();
        assert!(p.active());
        p.put(&io).unwrap();
        assert_eq!(p.put(&io), Err(HwError::Invalid));
        assert!(status(&io, ALL, 0));
        let clocks = io.clocks.borrow();
        assert_eq!(clocks[6] & 0x145, 0x144);
        assert_eq!(clocks[4] & 0x26, 0x20);
    }
    #[test]
    fn inconsistent_status_and_fence_timeout_fail_closed() {
        let io = Board::new(ALL);
        let mut p = Power::default();
        io.spm.borrow_mut()[0x170 / 4] &= !CAM_MAIN;
        assert_eq!(p.prepare(&io, Users::default()), Err(HwError::Busy));
        assert!(io.writes.borrow().is_empty());
        io.spm.borrow_mut()[0x170 / 4] |= CAM_MAIN;
        io.fail.set(Some((Bank::Infra, 0xdd8)));
        assert_eq!(p.prepare(&io, Users::default()), Err(HwError::Timeout));
        assert!(p.faulted());
        assert!(status(&io, ALL, ALL));
        assert_eq!(p.get(&io), Err(HwError::Io));
    }
    #[test]
    fn isp_pll_handoff_is_exact() {
        let pcw = 96 << 14;
        assert_eq!(isp_level_mhz(3 << 16, 1, pcw), Ok(624));
        for (mux, en, cfg) in [
            (0, 1, pcw),
            (3 << 16, 0, pcw),
            (3 << 16, 1, pcw + 1),
            (3 << 16, 1, pcw | (5 << 24)),
        ] {
            assert_eq!(isp_level_mhz(mux, en, cfg), Err(HwError::Range));
        }
    }
    #[test]
    fn cmdq_cannot_start_dma_before_pinning() {
        let mut state = Validate::default();
        let mut op = op(0, 36, 0);
        op.value = 1;
        assert_eq!(state.write(&op, |_, _| Ok(())), Err(-34));
        op.off = 0x208;
        op.value = 0x12340000;
        assert_eq!(state.write(&op, |_, _| Err(-5)), Err(-5));
        state
            .write(&op, |base, len| {
                assert_eq!((base, len), (0x12340000, 256));
                Ok(())
            })
            .unwrap();
        op.off = 0;
        op.value = 1;
        state.write(&op, |_, _| panic!()).unwrap();
        op.value = 2;
        assert_eq!(state.write(&op, |_, _| Ok(())), Err(-34));
    }
    #[test]
    fn dip_frame_validation_checks_tile_count_and_rsc_stride() {
        let mut m = [0; 580];
        assert_eq!(validate_mfb(MSS, &m, |_, _| Ok(())), Err(-22));
        m[577] = 1;
        assert_eq!(validate_mfb(MSS, &m, |_, _| Ok(())), Err(-34));
        m[64] = 0x1000;
        validate_mfb(MSS, &m, |base, len| {
            assert_eq!((base, len), (0x1000, 16));
            Ok(())
        })
        .unwrap();
        m[577] = 65;
        assert_eq!(validate_mfb(MSS, &m, |_, _| Ok(())), Err(-22));
        let mut r = [0; 42];
        r[1] = (3 << 16) | 32;
        for i in [2, 6, 20] {
            r[i] = 0x1000;
            r[i + 3] = 32;
        }
        r[5] = 31;
        assert_eq!(validate_rsc(&mut r, |_, _, v, _| Ok(v)), Err(-34));
        r[5] = 32;
        let mut lengths = Vec::new();
        validate_rsc(&mut r, |_, _, v, len| {
            lengths.push(len);
            Ok(v)
        })
        .unwrap();
        assert_eq!(lengths, [128, 128, 64]);
    }
    #[test]
    fn retained_owner_survives_external_votes_then_closes() {
        let io = Board::new(0);
        let mut power = Power::default();
        power.get(&io).unwrap();
        power.retain_last().unwrap();
        assert!(power.retained());
        io.writes.borrow_mut().clear();
        assert_eq!(
            power.prepare(
                &io,
                Users {
                    ccu: true,
                    ..Users::default()
                }
            ),
            Err(HwError::Busy)
        );
        power.get(&io).unwrap();
        assert!(io.writes.borrow().is_empty());
        power.retain_last().unwrap();
        power.prepare(&io, Users::default()).unwrap();
        assert!(status(&io, ALL, 0));
        assert!(power.prepared());
    }

    #[test]
    fn p2_waiter_completes_once_per_burst() {
        let mut slots = [Package::Empty];
        let key = [1, 2, 3, 4, 5];
        package_update(&mut slots, 0, key, 2).unwrap();
        assert_eq!(package_update(&mut slots, 0, key, 1), Err(-11));
        for _ in 0..2 {
            assert_eq!(package_wait(&mut slots, 1, [0; 5]), None);
            assert_eq!(package_wait(&mut slots, 1, key), Some(Ok(())));
            assert_eq!(package_wait(&mut slots, 1, key), None);
            assert_eq!(package_wait(&mut slots, 4, key), None);
            package_update(&mut slots, 2, key, 0).unwrap();
        }
        assert_eq!(package_wait(&mut slots, 4, key), Some(Ok(())));
        assert_eq!(package_wait(&mut slots, 4, key), None);
        package_update(&mut slots, 0, key, 0).unwrap();
        package_update(&mut slots, 3, key, 0).unwrap();
        assert_eq!(package_wait(&mut slots, 4, key), Some(Err(-5)));
    }

    #[derive(Default)]
    struct EngineMock {
        log: RefCell<Vec<(usize, u32)>>,
        busy: Cell<bool>,
    }
    impl ImageIo for EngineMock {
        fn write(&self, o: usize, v: u32) -> Result<(), i32> {
            self.log.borrow_mut().push((o, v));
            Ok(())
        }
        fn read(&self, o: usize) -> Result<u32, i32> {
            Ok(u32::from(o == 0x1f04 || o == 0x134 || self.busy.get()))
        }
        fn poll(&self, _: usize, _: u32, _: u32, _: u64) -> Result<(), i32> {
            if self.busy.get() {
                Err(-110)
            } else {
                Ok(())
            }
        }
    }
    #[test]
    fn raw_and_camsv_drain_before_reset() {
        for (sv, ctl, tg) in [(true, 0x20, 0x130), (false, 0x7c, 0x1f00)] {
            let io = EngineMock::default();
            reset_source(&io, sv).unwrap();
            assert_eq!(
                io.log.take(),
                [(tg + 4, 0), (ctl, 0), (ctl, 1), (ctl, 4), (ctl, 0)]
            );
            io.busy.set(true);
            assert_eq!(reset_source(&io, sv), Err(-110));
            assert_eq!(io.log.take(), [(tg + 4, 0)]);
        }
    }
    #[test]
    fn dip_busy_blocks_defaults_and_rsc_start_is_last() {
        let io = EngineMock::default();
        io.busy.set(true);
        assert_eq!(load_defaults(&io), Err(-16));
        assert!(io.log.take().is_empty());
        io.busy.set(false);
        load_defaults(&io).unwrap();
        assert_eq!(io.log.take(), tables::DEFAULTS);
        reset_rsc(&io).unwrap();
        assert_eq!(
            io.log.take(),
            [(0, 1), (0, 0x11), (0, 0x10), (0, 0), (4, 0)]
        );
        start_rsc(&io, &[0; 42]).unwrap();
        assert!(io.log.take().ends_with(&[(8, 0x1111), (4, 1)]));
        let mut m = [0; 388];
        m[385] = 1;
        execute_mfb(&io, MSF, &m).unwrap();
        assert!(io.log.take().ends_with(&[(0x7cc, 1), (0x7c8, 1)]));
    }

    #[test]
    fn cached_ion_handles_allow_first_prepare_without_a_retry() {
        let io = Board::new(0);
        let mut power = Power::default();
        let cached = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, VCU];
        let mut clocks = cached
            .iter()
            .filter(|&&ep| DmaUse::Mapping.votes(ep))
            .count();
        for ep in [0, 5, 7, 8] {
            assert!(DmaUse::Route.votes(ep));
            power.get(&io).unwrap();
            clocks += 1;
        }
        assert!(power.active());
        for _ in 0..4 {
            clocks -= 1;
            power.put(&io).unwrap();
        }
        assert_eq!(clocks, 0);
        assert!(!power.active() && !power.retained());
        drain_suspend(
            || {
                power
                    .prepare(
                        &io,
                        Users {
                            clocks: clocks != 0,
                            ..Users::default()
                        },
                    )
                    .map_err(|e| e.to_errno())
            },
            || panic!("first attempt must succeed"),
        )
        .unwrap();
        assert!(power.prepared());
        assert!(cached.iter().all(|&ep| !DmaUse::Mapping.votes(ep)));
    }
}
