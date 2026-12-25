// SPDX-License-Identifier: GPL-2.0-only
//! K10A ARC loader, run handshake and firmware-owned IPC layout.
#![forbid(unsafe_code)]
use crate::hw_traits::{Delay, HwError as Error, HwResult as Result, Mmio};

use core::sync::atomic::{AtomicI32, Ordering};

/// Single pending notification per HAL IRQ task. Zero denotes an empty slot.
pub struct Events([AtomicI32; 6]);
impl Events {
    /// Initialize all six IRQ slots empty.
    pub const fn new() -> Self {
        Self([const { AtomicI32::new(0) }; 6])
    }
    /// Discard notifications from the previous HAL session.
    pub fn clear(&self) {
        for event in &self.0 {
            event.store(0, Ordering::Release);
        }
    }
    /// Publish a notification and report whether its task index was valid.
    pub fn post(&self, index: usize, event: i32) -> bool {
        let Some(slot) = self.0.get(index) else {
            return false;
        };
        slot.store(event.wrapping_add(4), Ordering::Release);
        true
    }
    /// A probed device with no power vote may sleep waiting for its first IRQ.
    pub fn poll(&self, index: usize, online: bool) -> Result<Option<i32>> {
        let slot = self.0.get(index).ok_or(Error::Invalid)?;
        if !online {
            return Err(DOWN);
        }
        let value = slot.swap(0, Ordering::AcqRel);
        Ok((value != 0).then_some(value.wrapping_sub(4)))
    }
}
impl Default for Events {
    fn default() -> Self {
        Self::new()
    }
}

/// Only a missing vendor file permits the legacy filename. Validation
/// failures after a successful request must never select a second image.
pub fn request_firmware<T, S>(
    [primary, legacy]: [S; 2],
    mut request: impl FnMut(S) -> core::result::Result<T, i32>,
) -> core::result::Result<T, i32> {
    match request(primary) {
        Err(-2) => request(legacy),
        result => result,
    }
}

const M: u32 = 1 << 20;
const HOLD: u32 = 1 << 16;
const HALTED: u32 = 1 << 8;
const RUN: u32 = 1 << 4;
const CACHE: u32 = 0x10000000;
const DATA: u32 = 0x80000000;
const RX: usize = 0x3c00;
const TX: usize = 0x3d00;
const INPUT: usize = 0x3e00;
const OUTPUT: usize = 0x5200;
const IPC: usize = 0xce88;
const BUSY: u32 = 0x66669999;
const PROTOCOL: Error = Error::Errno(-71);
const fn info(n: u8) -> usize {
    0x80 + 4 * n as usize
}

#[derive(Clone, Copy)]
struct Segment {
    file: usize,
    address: u32,
    bytes: usize,
    memory: usize,
}
const SEGMENTS: [Segment; 4] = [
    Segment {
        file: 0xb4,
        address: 0,
        bytes: 0x290,
        memory: 0x290,
    },
    Segment {
        file: 0x344,
        address: CACHE + M,
        bytes: 0x136c4,
        memory: 0x136c4,
    },
    Segment {
        file: 0x13a08,
        address: CACHE + 2 * M,
        bytes: 0x8ea40,
        memory: 0x8ea40,
    },
    Segment {
        file: 0xa2448,
        address: DATA,
        bytes: 0xd0d4,
        memory: 0xd0d8,
    },
];

/// A checked image borrowing the firmware guard for both loading passes.
pub struct Image<'a>(&'a [u8]);
impl<'a> Image<'a> {
    /// Validate the pinned ELF32 ARC header and all four LOAD entries.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        let word = |off: usize| -> Result<u32> {
            let raw = bytes.get(off..off + 4).ok_or(Error::Invalid)?;
            Ok(u32::from_le_bytes(
                raw.try_into().map_err(|_| Error::Invalid)?,
            ))
        };
        if bytes.len() != 2_654_760
            || !bytes.starts_with(b"\x7fELF\x01\x01\x01")
            || word(16)? != 0x00c30002
            || word(24)? != 0xc4
            || word(28)? != 52
            || word(40)? != 0x00200034
            || word(44)? & 0xffff != 4
        {
            return Err(Error::Invalid);
        }
        for (i, s) in SEGMENTS.iter().enumerate() {
            for (j, value) in [
                1,
                s.file as u32,
                s.address,
                s.address,
                s.bytes as u32,
                s.memory as u32,
            ]
            .into_iter()
            .enumerate()
            {
                if word(52 + 32 * i + 4 * j)? != value {
                    return Err(Error::Invalid);
                }
            }
            if s.bytes > s.memory || s.file + s.bytes > bytes.len() {
                return Err(Error::Range);
            }
        }
        Ok(Self(bytes))
    }
    /// Populate code and data relative to the ARC cache window.
    pub fn external(&self, window: &mut [u8]) -> Result {
        for s in &SEGMENTS[1..=2] {
            let off = (s.address - CACHE) as usize;
            let dst = window.get_mut(off..off + s.memory).ok_or(Error::Range)?;
            let src = self.0.get(s.file..s.file + s.bytes).ok_or(Error::Range)?;
            let (payload, bss) = dst.split_at_mut(src.len());
            payload.copy_from_slice(src);
            bss.fill(0);
            if payload != src {
                return Err(Error::Io);
            }
        }
        Ok(())
    }
    fn sram(&self, s: Segment, bank: &mut impl Mmio) -> Result {
        for verify in [false, true] {
            for off in (0..s.memory).step_by(4) {
                let p = s.file.checked_add(off).ok_or(Error::Range)?;
                let val = if off < s.bytes {
                    u32::from_le_bytes(
                        self.0
                            .get(p..)
                            .and_then(|tail| tail.get(..4))
                            .ok_or(Error::Range)?
                            .try_into()
                            .map_err(|_| Error::Invalid)?,
                    )
                } else {
                    0
                };
                if !verify {
                    bank.write32(off, val)?
                } else if bank.read32(off)? != val {
                    return Err(Error::Io);
                }
            }
        }
        Ok(())
    }
}

#[derive(Clone, Copy)]
/// M4U client selected for a coherent buffer.
pub enum Port {
    /// Executable cache aperture.
    Code,
    /// Reference and log aperture.
    Control,
}
impl Port {
    /// Check the complete DMA span before narrowing the address.
    pub fn check(self, addr: u64, len: usize) -> Result<u32> {
        let lo = match self {
            Self::Code => 0x240000000,
            Self::Control => 0x244000000,
        };
        if len == 0
            || addr & 4095 != 0
            || addr < lo
            || addr
                .checked_add(len as u64)
                .is_none_or(|end| end > lo + 0x4000000)
        {
            return Err(Error::Range);
        }
        Ok(addr as u32)
    }
}
/// Validated remap and control addresses.
pub struct Mapping {
    offset: u32,
    ctrl: u32,
    reference: u32,
    level: u32,
    tags: u32,
}
impl Mapping {
    /// Validate disjoint control buffers and align the reference window.
    pub fn new(code: u64, ctrl: u64, reference: u64) -> Result<Self> {
        let offset = Port::Code.check(code, 8 << 20)? - CACHE;
        let ctrl = Port::Control.check(ctrl, 4 << 20)?;
        let reference = Port::Control.check(reference, 8 << 20)?;
        let aligned = (reference + 4 * M - 1) & !(4 * M - 1);
        if ctrl < reference + 8 * M && reference < ctrl + 4 * M {
            return Err(Error::Range);
        }
        Ok(Self {
            offset,
            ctrl,
            reference: aligned,
            level: 0,
            tags: 0,
        })
    }
}

/// Shared HAL state. The type parameters own pins, code memory and IRQ lease.
pub struct Session<B, C, R> {
    buffers: [Option<(u32, B)>; 2],
    code: Option<(u64, C)>,
    log: Option<[u32; 2]>,
    external: bool,
    internal: bool,
    live: Option<R>,
}
impl<B, C, R> Default for Session<B, C, R> {
    fn default() -> Self {
        Self {
            buffers: [None, None],
            code: None,
            log: None,
            external: false,
            internal: false,
            live: None,
        }
    }
}
const DOWN: Error = Error::Errno(-112);
impl<B, C, R> Session<B, C, R> {
    /// Resolve a batch transactionally, allowing separate control/reference imports.
    pub fn import(
        &mut self,
        ids: &[u32],
        mut lookup: impl FnMut(i32) -> Result<(usize, u32, B)>,
    ) -> Result {
        self.idle()?;
        let mut pending = [None, None];
        for &id in ids.iter().take(200).take_while(|&&id| id != u32::MAX) {
            let (size, low, buf) = lookup(id as i32)?;
            let dst = match size {
                4194304 => &mut pending[0],
                8388608 => &mut pending[1],
                _ => return Err(Error::Errno(-18)),
            };
            if dst.is_some() {
                return Err(Error::Errno(-18));
            }
            Port::Control.check((2u64 << 32) | u64::from(low), size)?;
            *dst = Some((low, buf));
        }
        if pending.iter().all(Option::is_none) {
            return Err(Error::Invalid);
        }
        for (current, new) in self.buffers.iter_mut().zip(pending) {
            if new.is_some() {
                *current = new
            }
        }
        Ok(())
    }
    /// Reject mutations while ARC can access the inputs.
    pub fn idle(&self) -> Result {
        if self.live.is_some() {
            Err(Error::Busy)
        } else {
            Ok(())
        }
    }
    /// Handle both 40-byte allocation requests. Only uncached 8 MiB code is supported.
    pub fn allocate(
        &mut self,
        on: bool,
        length: u32,
        cached: u32,
        alloc: impl FnOnce() -> Result<(u64, C)>,
    ) -> Result {
        self.idle()?;
        if cached != 0 {
            return Err(Error::Invalid);
        }
        if on {
            if length != 8 * M || self.code.is_some() {
                return Err(Error::Invalid);
            }
            let (address, buffer) = alloc()?;
            Port::Code.check(address, 8 << 20)?;
            self.code = Some((address, buffer));
        } else {
            if self.awake() {
                return Err(Error::Busy);
            }
            self.code = None;
            self.external = false;
        }
        Ok(())
    }
    /// Mark images valid only after a successful load.
    pub fn load(&mut self, which: u32, load: impl FnOnce(Option<&mut C>) -> Result) -> Result {
        self.idle()?;
        match which {
            1 => {
                self.external = false;
                load(Some(&mut self.code.as_mut().ok_or(Error::Invalid)?.1))?;
                self.external = true;
            }
            0 if self.awake() => {
                self.internal = false;
                load(None)?;
                self.internal = true;
            }
            0 => return Err(DOWN),
            _ => return Err(Error::Invalid),
        }
        Ok(())
    }
    /// Validate POWER before replacing a live session.
    pub fn check_power(&self, state: u32, log: [u32; 2]) -> Result {
        if !matches!(state, 1 | 2) {
            return Err(Error::Invalid);
        }
        let ctrl = self.buffers[0].as_ref().ok_or(Error::Range)?.0;
        if ctrl == 0 || log != [ctrl, ctrl.checked_add(M).ok_or(Error::Range)?] {
            return Err(Error::Range);
        }
        if self.awake() && state != 2 {
            return Err(Error::Busy);
        }
        Ok(())
    }
    /// Called after acquiring ISP routes, before enabling the local clock.
    pub fn powered(&mut self, log: [u32; 2]) {
        self.log = Some(log)
    }
    /// Includes powered sessions before RUN.
    pub fn awake(&self) -> bool {
        self.log.is_some()
    }
    /// Validate all six words before narrowing or publishing a RUN address.
    pub fn mapping(&self, args: [u32; 6]) -> Result<Mapping> {
        if !self.external || !self.internal || !self.awake() || self.live.is_some() {
            return Err(DOWN);
        }
        let [level, tags, ctrl, reference, mb, backup] = args;
        self.check_power(2, self.log.ok_or(DOWN)?)?;
        let base = self.buffers[1].as_ref().ok_or(Error::Range)?.0;
        if ctrl != self.buffers[0].as_ref().ok_or(Error::Range)?.0
            || base == 0
            || reference.checked_sub(base).is_none_or(|d| d > 4 * M)
            || reference & (4 * M - 1) != 0
            || mb != 4
            || ctrl.checked_add(2 * M) != Some(backup)
        {
            return Err(Error::Range);
        }
        let mut map = Mapping::new(
            self.code.as_ref().ok_or(DOWN)?.0,
            (2u64 << 32) | u64::from(ctrl),
            (2u64 << 32) | u64::from(base),
        )?;
        map.reference = reference;
        map.level = level;
        map.tags = tags;
        Ok(map)
    }
    /// Commit a completed handshake.
    pub fn started(&mut self, r: R) {
        self.live = Some(r)
    }
    /// The running capability authorizes IPC.
    pub fn running(&self) -> Result<&R> {
        self.live.as_ref().ok_or(DOWN)
    }
    /// Transfer IRQ ownership to the shutdown path.
    pub fn stop(&mut self) -> Option<R> {
        self.internal = false;
        self.live.take()
    }
    /// Call after reset and clock disable. External code survives POWER(0).
    pub fn off(&mut self) {
        self.log = None;
        self.internal = false;
    }
    /// Final close drops mappings only after power-off.
    pub fn release(&mut self) -> Result {
        if self.awake() || self.live.is_some() {
            return Err(Error::Busy);
        }
        *self = Self::default();
        Ok(())
    }
}

/// Sleep and measure real elapsed time, including preemption.
pub trait Timer: Delay {
    /// Monotonic microseconds.
    fn now_us(&self) -> u64;
}
fn poll(
    bank: &mut impl Mmio,
    reg: usize,
    condition: impl Fn(u32) -> bool,
    timer: &mut impl Timer,
    step: u32,
    timeout: u64,
) -> Result {
    let start = timer.now_us();
    loop {
        if condition(bank.read32(reg)?) {
            return Ok(());
        }
        if timer.now_us().wrapping_sub(start) >= timeout {
            return Err(Error::Timeout);
        }
        timer.delay_us(step);
    }
}

/// CAM_MAIN CCU clock gate.
pub struct Gate;
impl Gate {
    /// Write the set or clear alias and verify status.
    pub fn set(cg: &mut impl Mmio, on: bool) -> Result {
        let bit = 1 << 13;
        cg.write32(if on { 8 } else { 4 }, bit)?;
        if (cg.read32(0)? & bit == 0) != on {
            return Err(Error::Io);
        }
        Ok(())
    }
}
/// Require the ISP-owned parent domains and mux before accessing CAM.
pub fn powered(spm: &mut impl Mmio, top: &mut impl Mmio, infra: &mut impl Mmio) -> Result {
    let required = (1 << 19) | (1 << 23);
    if spm.read32(0x16c)? & spm.read32(0x170)? & required != required
        || spm.read32(0x35c)? & 0x111f != 13
        || (top.read32(0x30)? >> 24) & 0x8f != 8
    {
        return Err(Error::Errno(-112));
    }
    for (reg, mask) in [(0x710, 2), (0x2d0, 0x3f), (0x250, 1 << 22)] {
        if infra.read32(reg)? & mask != 0 {
            return Err(Error::Busy);
        }
    }
    Ok(())
}

fn reset(regs: &mut impl Mmio, value: u32) -> Result {
    regs.write32(0, value)?;
    if (regs.read32(0)? ^ value) & HOLD != 0 {
        return Err(Error::Io);
    }
    Ok(())
}
/// Assert local reset before releasing DMA memory.
pub fn hold(regs: &mut impl Mmio, timer: &mut impl Timer) -> Result {
    reset(regs, HOLD)?;
    timer.delay_us(100);
    Ok(())
}
fn set_control(regs: &mut impl Mmio) -> Result {
    regs.update32(12, 64, 64)?;
    if regs.read32(12)? & 64 == 0 {
        return Err(Error::Io);
    }
    Ok(())
}
/// Interrupt delivery tracks the two firmware initialization barriers.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum IrqStage {
    /// Acknowledge interrupts before asking the ARC to run.
    Acknowledge,
    /// Consume notifications only after validating and clearing the rings.
    Receive,
}
/// Only a successful run handshake grants the IPC capability.
pub struct Running([u32; 6]);
/// Pulse reset, verify both SRAM banks and complete all three handshakes.
pub fn start(
    regs: &mut impl Mmio,
    program: &mut impl Mmio,
    data: &mut impl Mmio,
    timer: &mut impl Timer,
    image: &Image<'_>,
    map: Mapping,
    notify: impl FnMut(IrqStage),
) -> Result<Running> {
    wake(
        regs,
        [map.ctrl, map.ctrl.checked_add(M).ok_or(Error::Range)?],
    )?;
    internal(regs, program, data, timer, image)?;
    handshake(regs, data, timer, image, map, notify)
}
/// Apply local reset, set control bit 6 and publish the HAL log addresses.
pub fn wake(regs: &mut impl Mmio, log: [u32; 2]) -> Result {
    reset(regs, 0xff3ffcff)?;
    reset(regs, HOLD)?;
    set_control(regs)?;
    regs.write32(info(2), log[0])?;
    regs.write32(info(3), log[1])
}
/// Reset ARC and verify the two SRAM segments while halted.
pub fn internal(
    regs: &mut impl Mmio,
    program: &mut impl Mmio,
    data: &mut impl Mmio,
    timer: &mut impl Timer,
    image: &Image<'_>,
) -> Result {
    reset(regs, 0xff3ffcff)?;
    reset(regs, HOLD)?;
    for value in [0, HOLD, 0] {
        reset(regs, value)?;
        timer.delay_us(10);
    }
    poll(regs, 0x28, |x| x & HALTED != 0, timer, 100, 6000)?;
    image.sram(SEGMENTS[0], program)?;
    image.sram(SEGMENTS[3], data)?;
    if regs.read32(0x28)? & HALTED == 0 {
        return Err(Error::Io);
    }
    set_control(regs)
}
/// Publish a checked RUN descriptor and wait for ARC and mailbox readiness.
pub fn handshake(
    regs: &mut impl Mmio,
    data: &mut impl Mmio,
    timer: &mut impl Timer,
    image: &Image<'_>,
    map: Mapping,
    mut notify: impl FnMut(IrqStage),
) -> Result<Running> {
    if regs.read32(0x28)? & HALTED == 0 || regs.read32(12)? & 64 == 0 {
        return Err(Error::Busy);
    }
    for (reg, value) in [
        (0x20, map.offset),
        (info(2), map.ctrl),
        (info(3), map.ctrl.checked_add(M).ok_or(Error::Range)?),
        (info(4), map.level),
        (info(5), map.tags),
        (info(6), map.reference.wrapping_sub(map.offset) | 4),
        (info(21), map.ctrl),
    ] {
        regs.write32(reg, value)?;
        if regs.read32(reg)? != value {
            return Err(Error::Io);
        }
    }
    data.write32(20, map.ctrl.checked_add(2 * M).ok_or(Error::Range)?)?;
    regs.update32(0x2c, 0x33, 0x33)?;
    if regs.read32(0x2c)? & 0x33 != 0x33 {
        return Err(Error::Io);
    }
    notify(IrqStage::Acknowledge);
    regs.update32(0x24, RUN, RUN)?;
    let ack = poll(regs, 0x28, |x| x & RUN != 0, timer, 5, 100000);
    regs.update32(0x24, RUN, 0)?;
    ack?;
    poll(regs, info(8), |x| x == 0xffff0000, timer, 60, 2000000)?;
    if regs.read32(info(0))? != RX as u32 || regs.read32(info(1))? != TX as u32 {
        return Err(PROTOCOL);
    }
    for off in (0..200).step_by(4) {
        data.write32(RX + off, 0)?;
        data.write32(TX + off, 0)?;
    }
    notify(IrqStage::Receive);
    regs.write32(info(8), 0)?;
    poll(regs, info(8), |x| x == 0xffff00a5, timer, 60, 2000000)?;
    layout(data)?;
    // _struct_size_map is immutable and in pinned LOAD segment 2.
    let mut sizes = [0; 6];
    let base = SEGMENTS[2].file + 0x61b4;
    for (dst, word) in sizes.iter_mut().zip(
        image
            .0
            .get(base..base + 24)
            .ok_or(Error::Range)?
            .as_chunks::<4>()
            .0,
    ) {
        *dst = u32::from_le_bytes(*word);
    }
    Ok(Running(sizes))
}
fn layout(data: &mut impl Mmio) -> Result {
    for (n, expected) in [
        DATA + INPUT as u32,
        DATA + OUTPUT as u32,
        INPUT as u32,
        OUTPUT as u32,
        IPC as u32,
    ]
    .into_iter()
    .enumerate()
    {
        if data.read32(4 * n)? != expected {
            return Err(PROTOCOL);
        }
    }
    Ok(())
}

/// Bounded synchronous IPC envelope.
pub struct Request {
    feature: u32,
    command: u32,
    slot: u32,
    input: usize,
    output: usize,
}
impl Request {
    /// Check feature, sensor selector and both buffer lengths.
    pub fn new(feature: u32, command: u32, slot: u32, input: u32, output: u32) -> Result<Self> {
        if !(1..=5).contains(&feature)
            || (slot > 4 && slot != u32::MAX)
            || input > 5120
            || output > 2048
        {
            return Err(Error::Invalid);
        }
        Ok(Self {
            feature,
            command,
            slot,
            input: input as usize,
            output: output as usize,
        })
    }
}
impl Running {
    /// Never follow an arbitrary firmware address supplied through INFO10.
    pub fn sizes(&self, regs: &mut impl Mmio) -> Result<[u32; 6]> {
        if regs.read32(info(10))? != 0x102061b4 {
            return Err(PROTOCOL);
        }
        Ok(self.0)
    }
    /// Request ARC shutdown and wait for idle.
    pub fn stop(&self, regs: &mut impl Mmio, timer: &mut impl Timer) -> Result {
        regs.write32(info(9), 3)?;
        regs.update32(0x3c, 1, 1)?;
        poll(regs, 0x28, |x| x & (HALTED | 4096) != 0, timer, 80, 20000)
    }
    /// Publish a request and overwrite the bounce buffer with the reply.
    pub fn send(
        &self,
        regs: &mut impl Mmio,
        data: &mut impl Mmio,
        timer: &mut impl Timer,
        q: Request,
        bounce: &mut [u8],
    ) -> Result {
        if bounce.len() < q.input.max(q.output) {
            return Err(Error::Invalid);
        }
        layout(data)?;
        let seq = data.read32(IPC)?;
        if data.read32(IPC + 4)? != seq {
            return Err(Error::Busy);
        }
        for (i, chunk) in bounce[..q.input].chunks(4).enumerate() {
            let mut word = [0; 4];
            word[..chunk.len()].copy_from_slice(chunk);
            data.write32(INPUT + i * 4, u32::from_le_bytes(word))?;
        }
        data.write32(IPC + 32, BUSY)?;
        for (index, value) in [
            seq.wrapping_add(1),
            q.feature,
            q.command,
            DATA + INPUT as u32,
            DATA + OUTPUT as u32,
            0,
            q.slot,
        ]
        .into_iter()
        .enumerate()
        {
            data.write32(IPC + if index == 0 { 0 } else { 4 * index + 4 }, value)?;
        }
        regs.update32(0x3c, 1, 1)?;
        poll(data, IPC + 32, |v| v != BUSY, timer, 20, 300000)?;
        for (i, chunk) in bounce[..q.output].chunks_mut(4).enumerate() {
            let word = data.read32(OUTPUT + i * 4)?.to_le_bytes();
            chunk.copy_from_slice(&word[..chunk.len()]);
        }
        Ok(())
    }
}

/// IRQ notifications are distinct from synchronous command completions.
pub fn drain(
    regs: &mut impl Mmio,
    data: &mut impl Mmio,
    receiving: bool,
    mut notify: impl FnMut(usize, i32),
) -> Result {
    regs.write32(0x54, 255)?;
    regs.read32(0x58)?;
    if !receiving {
        return Ok(());
    }
    let mut front = data.read32(RX)?;
    for _ in 0..8 {
        let rear = data.read32(RX + 4)?;
        if front >= 8 || rear >= 8 {
            return Err(PROTOCOL);
        }
        if front == rear {
            break;
        }
        front = (front + 1) & 7;
        let slot = RX + 8 + front as usize * 24;
        match data.read32(slot + 4)? {
            0 => {
                let idx = data.read32(slot + 8)?;
                if idx <= 1 {
                    notify(0, idx as i32)
                }
            }
            1 => notify(0, -1),
            2 => notify(0, -2),
            3 => match data.read32(slot + 20)? {
                n @ 0..=4 => notify(n as usize + 1, n as i32),
                5 => {
                    for i in 1..=5 {
                        notify(i, 5)
                    }
                }
                _ => {}
            },
            _ => {}
        }
        data.write32(RX, front)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{Access, MockDelay, MockMmio};
    use std::{vec, vec::Vec};
    #[test]
    fn pre_power_wait_sleeps_until_event_or_remove() {
        let events = Events::new();
        assert_eq!(events.poll(0, true), Ok(None));
        assert_eq!(events.poll(0, false), Err(DOWN));
        assert_eq!(events.poll(6, true), Err(Error::Invalid));
        assert!(events.post(0, 0));
        assert_eq!(events.poll(0, true), Ok(Some(0)));
        assert_eq!(events.poll(0, true), Ok(None));
    }

    #[test]
    fn flush_delivered_once_and_discarded_across_sessions() {
        let events = Events::new();
        assert!(events.post(0, -3));
        assert_eq!(events.poll(0, true), Ok(Some(-3)));
        assert_eq!(events.poll(0, true), Ok(None));
        assert!(events.post(0, -3));
        assert!(events.post(5, 7));
        events.clear();
        for index in 0..6 {
            assert_eq!(events.poll(index, true), Ok(None));
        }
    }

    #[test]
    fn firmware_fallback_only_on_enoent() {
        for first in [Ok(1), Err(-2), Err(-13), Err(-5)] {
            let mut calls = 0;
            let result = request_firmware([c"lib3a.ccu", c"chopin-lib3a.ccu"], |name| {
                calls += 1;
                if calls == 1 {
                    assert_eq!(name, c"lib3a.ccu");
                    first
                } else {
                    assert_eq!(name, c"chopin-lib3a.ccu");
                    Ok(2)
                }
            });
            let fallback = first == Err(-2);
            assert_eq!(calls, if fallback { 2 } else { 1 });
            assert_eq!(result, if fallback { Ok(2) } else { first });
        }
    }

    impl Timer for MockDelay {
        fn now_us(&self) -> u64 {
            self.elapsed_us
        }
    }
    fn firmware() -> Vec<u8> {
        let mut b = vec![0; 2654760];
        b[..7].copy_from_slice(b"\x7fELF\x01\x01\x01");
        for (off, val) in [
            (16, 0xc30002u32),
            (24, 0xc4),
            (28, 52),
            (40, 0x200034),
            (44, 4),
        ] {
            b[off..off + 4].copy_from_slice(&val.to_le_bytes());
        }
        for (i, (start, addr, len, mem)) in [
            (180, 0, 0x290, 0x290),
            (0x344, 0x10100000, 0x136c4, 0x136c4),
            (0x13a08, 0x10200000, 0x8ea40, 0x8ea40),
            (0xa2448, 0x80000000, 0xd0d4, 0xd0d8),
        ]
        .into_iter()
        .enumerate()
        {
            for (j, v) in [1u32, start, addr, addr, len, mem].into_iter().enumerate() {
                let p = 52 + 32 * i + 4 * j;
                b[p..p + 4].copy_from_slice(&v.to_le_bytes());
            }
            b[start as usize..(start + len) as usize].fill(i as u8 + 1);
        }
        b
    }
    fn mapping() -> Mapping {
        Mapping::new(0x240000000, 0x244000000, 0x244500000).unwrap()
    }
    fn shared() -> MockMmio {
        let mut m = MockMmio::default();
        for (i, v) in [0x80003e00, 0x80005200, 0x3e00, 0x5200, 0xce88]
            .into_iter()
            .enumerate()
        {
            m.regs.insert(4 * i, v);
        }
        m
    }
    #[test]
    fn both_ddr_segments_use_cache_relative_offsets() {
        let bytes = firmware();
        let image = Image::parse(&bytes).unwrap();
        let mut window = vec![0xff; 4 << 20];
        image.external(&mut window).unwrap();
        assert_eq!(window[0], 255);
        assert!(window[0x100000..0x1136c4].iter().all(|&x| x == 2));
        assert!(window[0x200000..0x28ea40].iter().all(|&x| x == 3));
        assert_eq!(image.external(&mut window[..0x28ea3f]), Err(Error::Range));
    }
    #[test]
    fn malformed_elf_and_invalid_dma_rejected() {
        let mut bytes = firmware();
        assert!(Image::parse(&bytes[..51]).is_err());
        for i in 0..4 {
            let p = 52 + i * 32 + 12;
            bytes[p] ^= 1;
            assert!(Image::parse(&bytes).is_err());
            bytes[p] ^= 1;
        }
        assert!(Mapping::new(0x244000000, 0x244000000, 0x244500000).is_err());
        assert!(Mapping::new(0x240000000, 0x244000000, 0x244100000).is_err());
        assert!(Port::Control.check(0x247fff000, 8192).is_err());
    }
    #[test]
    fn arc_release_load_bss_and_handshake() {
        let bytes = firmware();
        let image = Image::parse(&bytes).unwrap();
        let (mut regs, mut program, mut data) = (
            MockMmio::default(),
            MockMmio::default(),
            MockMmio::default(),
        );
        regs.regs
            .extend([(0x28, 0x110), (0x80, 0x3c00), (0x84, 0x3d00)]);
        regs.script(0xa0, [Ok(0xffff0000), Ok(0xffff00a5)]);
        // SRAM readback precedes publication of firmware-owned offsets.
        for (off, v) in shared().regs {
            data.script(off, [Ok(0x04040404), Ok(v)])
        }
        let mut time = MockDelay::default();
        let mut stages = Vec::new();
        let running = start(
            &mut regs,
            &mut program,
            &mut data,
            &mut time,
            &image,
            mapping(),
            |stage| stages.push(stage),
        )
        .unwrap();
        assert_eq!(stages, [IrqStage::Acknowledge, IrqStage::Receive]);
        let writes = regs
            .log
            .iter()
            .filter_map(|a| match a {
                Access::Write(0, v) => Some(*v),
                _ => None,
            })
            .collect::<Vec<_>>();
        assert_eq!(writes, [0xff3ffcff, HOLD, 0xff3ffcff, HOLD, 0, HOLD, 0]);
        assert_eq!(time.elapsed_us, 30);
        assert_eq!(regs.regs[&0x20], 0x30000000);
        assert_eq!(regs.regs[&0x24] & RUN, 0);
        assert_eq!(regs.regs[&0x98], 0x14800004);
        assert_eq!(program.regs[&0x28c], 0x01010101);
        assert_eq!(data.regs[&0xd0d4], 0);
        assert_eq!(data.regs[&20], 0x44200000);
        assert_eq!(data.regs[&RX], 0);
        running.stop(&mut regs, &mut time).unwrap();
        hold(&mut regs, &mut time).unwrap();
        assert_eq!(regs.regs[&0], HOLD);
    }
    #[test]
    fn missing_halt_never_programs_memory() {
        let bytes = firmware();
        let mut program = MockMmio::default();
        let mut time = MockDelay::default();
        assert!(matches!(
            start(
                &mut MockMmio::default(),
                &mut program,
                &mut MockMmio::default(),
                &mut time,
                &Image::parse(&bytes).unwrap(),
                mapping(),
                |_| panic!("IRQ enabled before SRAM load")
            ),
            Err(Error::Timeout)
        ));
        assert!(program.log.is_empty());
        assert_eq!(time.elapsed_us, 6030);
    }
    #[test]
    fn ipc_round_trip_zero_pads_wraps_sequence_and_preserves_tail() {
        let mut ram = shared();
        ram.regs.extend([
            (IPC, u32::MAX),
            (IPC + 4, u32::MAX),
            (OUTPUT, 0x87654321),
            (OUTPUT + 4, 0x11),
        ]);
        ram.script(IPC + 32, [Ok(BUSY), Ok(0)]);
        let mut regs = MockMmio::default();
        regs.regs.insert(0x3c, 0x80);
        let mut buf = [1, 2, 3, 4, 5, 0xaa];
        Running([0; 6])
            .send(
                &mut regs,
                &mut ram,
                &mut MockDelay::default(),
                Request::new(2, 0x123, 4, 5, 5).unwrap(),
                &mut buf,
            )
            .unwrap();
        assert_eq!(ram.regs[&INPUT], 0x04030201);
        assert_eq!(ram.regs[&(INPUT + 4)], 5);
        assert_eq!(ram.regs[&IPC], 0);
        assert_eq!(ram.regs[&(IPC + 8)], 2);
        assert_eq!(ram.regs[&(IPC + 12)], 0x123);
        assert_eq!(ram.regs[&(IPC + 28)], 4);
        assert_eq!(regs.regs[&0x3c], 0x81);
        assert_eq!(buf, [0x21, 0x43, 0x65, 0x87, 0x11, 0xaa]);
    }
    #[test]
    fn ipc_rejects_bad_layout_busy_and_timeout() {
        for (feature, slot, n, m) in [
            (0, 0, 0, 0),
            (6, 0, 0, 0),
            (1, 5, 0, 0),
            (1, 4, 5121, 0),
            (1, 4, 0, 2049),
        ] {
            assert!(Request::new(feature, 0, slot, n, m).is_err())
        }
        let send = |ram: &mut MockMmio| {
            Running([0; 6]).send(
                &mut MockMmio::default(),
                ram,
                &mut MockDelay::default(),
                Request::new(1, 0, u32::MAX, 0, 0).unwrap(),
                &mut [],
            )
        };
        assert_eq!(send(&mut MockMmio::default()), Err(PROTOCOL));
        let mut ram = shared();
        ram.regs.insert(IPC + 4, 1);
        assert_eq!(send(&mut ram), Err(Error::Busy));
        assert_eq!(send(&mut shared()), Err(Error::Timeout));
    }
    #[test]
    fn irq_ring_wrap_and_af_notifications() {
        let mut ram = shared();
        ram.regs
            .extend([(RX, 7), (RX + 4, 0), (RX + 12, 3), (RX + 28, 5)]);
        let mut notices = Vec::new();
        drain(&mut MockMmio::default(), &mut ram, true, |i, n| {
            notices.push((i, n))
        })
        .unwrap();
        assert_eq!(notices, [(1, 5), (2, 5), (3, 5), (4, 5), (5, 5)]);
        assert_eq!(ram.regs[&RX], 0);
    }

    #[test]
    fn hal_session_from_import_through_ipc_and_final_close() {
        use core::cell::Cell;
        struct Pin<'a>(&'a Cell<i32>);
        impl Drop for Pin<'_> {
            fn drop(&mut self) {
                self.0.set(self.0.get() - 1)
            }
        }
        for killed in [false, true] {
            let pins = Cell::new(0);
            let pin = || {
                pins.set(pins.get() + 1);
                Pin(&pins)
            };
            let lookup = |fd| match fd {
                5 => Ok((4 << 20, 0x44000000, pin())),
                6 => Ok((8 << 20, 0x44500000, pin())),
                _ => Err(Error::NoDev),
            };
            let mut s = Session::default();
            assert_eq!(s.import(&[u32::MAX], lookup), Err(Error::Invalid));
            assert!(s.import(&[5, 5], lookup).is_err());
            assert_eq!(pins.get(), 0);
            s.import(&[5, 6, u32::MAX, 7], lookup).unwrap();
            assert_eq!(pins.get(), 2);
            assert!(s.import(&[5, 7], lookup).is_err());
            s.import(&[5], lookup).unwrap();
            assert_eq!(pins.get(), 2);
            let args = [3, 7, 0x44000000, 0x44800000, 4, 0x44200000];
            assert!(s.mapping(args).is_err());
            let alloc = || Ok((0x240000000, (pin(), vec![0; 8 << 20])));
            assert!(s.allocate(true, M, 0, alloc).is_err());
            assert!(s.allocate(true, 8 * M, 1, alloc).is_err());
            s.allocate(true, 8 * M, 0, alloc).unwrap();
            assert_eq!(pins.get(), 3);
            let bytes = firmware();
            let image = Image::parse(&bytes).unwrap();
            s.load(1, |buf| image.external(&mut buf.unwrap().1))
                .unwrap();
            assert_eq!(s.load(0, |_| unreachable!()), Err(DOWN));
            let log = [0x44000000, 0x44100000];
            assert_eq!(s.check_power(1, [0, 0]), Err(Error::Range));
            s.check_power(1, log).unwrap();
            s.powered(log);
            assert_eq!(s.check_power(1, log), Err(Error::Busy));
            s.check_power(2, log).unwrap();
            assert_eq!(s.allocate(false, 0, 0, alloc), Err(Error::Busy));
            let (mut regs, mut program, mut data, mut timer) = (
                MockMmio::default(),
                MockMmio::default(),
                MockMmio::default(),
                MockDelay::default(),
            );
            wake(&mut regs, log).unwrap();
            regs.regs
                .extend([(0x28, 0x110), (0x80, 0x3c00), (0x84, 0x3d00)]);
            regs.script(0xa0, [Ok(0xffff0000), Ok(0xffff00a5)]);
            for (off, v) in shared().regs {
                data.script(off, [Ok(0x04040404), Ok(v)])
            }
            s.load(0, |_| {
                internal(&mut regs, &mut program, &mut data, &mut timer, &image)
            })
            .unwrap();
            for i in 2..6 {
                let mut bad = args;
                bad[i] += 1;
                assert!(s.mapping(bad).is_err())
            }
            let map = s.mapping(args).unwrap();
            let live = handshake(&mut regs, &mut data, &mut timer, &image, map, |_| {}).unwrap();
            assert_eq!(regs.regs[&info(4)], 3);
            assert_eq!(regs.regs[&info(5)], 7);
            s.started((live, pin()));
            assert_eq!(s.import(&[5], lookup), Err(Error::Busy));
            assert_eq!(s.load(1, |_| unreachable!()), Err(Error::Busy));
            // Firmware keeps its mailbox layout published after the handshake.
            data.regs.extend(shared().regs);
            data.script(IPC + 32, [Ok(0)]);
            s.running()
                .unwrap()
                .0
                .send(
                    &mut regs,
                    &mut data,
                    &mut timer,
                    Request::new(1, 1, 0, 0, 0).unwrap(),
                    &mut [],
                )
                .unwrap();
            assert_eq!(s.release(), Err(Error::Busy));
            let (live, irq) = s.stop().unwrap();
            live.stop(&mut regs, &mut timer).unwrap();
            drop(irq);
            hold(&mut regs, &mut timer).unwrap();
            s.off();
            assert!(!s.awake() && s.running().is_err());
            if !killed {
                s.allocate(false, 0, 0, alloc).unwrap();
                assert_eq!(pins.get(), 2);
            }
            s.release().unwrap();
            assert_eq!(pins.get(), 0);
        }
    }
}
