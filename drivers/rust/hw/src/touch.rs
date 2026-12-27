// SPDX-License-Identifier: GPL-2.0-only
//! Novatek NT36672C protocol, display transitions and Type B contacts.
#![forbid(unsafe_code)]

use crate::hw_traits::{Delay, HwError, HwResult, SpiBus};

/// Size of the pinned K10A FW02 image.
pub const FW_SIZE: usize = 139_264;
/// Digest of the verified panel-specific runtime image, checked on cache fill.
pub const FW_DIGEST: [u8; 32] = [
    0x11, 0x04, 0x54, 0xa1, 0xba, 0xdf, 0xb7, 0xac, 0x2e, 0x43, 0x45, 0x94, 0x46, 0x5f, 0xdb, 0xc8,
    0x03, 0x42, 0x20, 0x0e, 0x59, 0x58, 0x0a, 0xab, 0xf2, 0xfb, 0x4f, 0xaa, 0xcf, 0x2b, 0xfd, 0xff,
];
/// Stock panel-specific image or the default image for an unknown panel.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Firmware {
    /// K10A 36_02_0a.
    First,
    /// K10A 42_02_0b.
    Second,
    /// No usable panel identity.
    DefaultFirst,
}

impl Firmware {
    /// Exact /chosen/bootargs tokens, as emitted by the K10A bootloader.
    pub fn select(args: &[u8]) -> Self {
        match args
            .split(u8::is_ascii_whitespace)
            .find_map(|arg| arg.strip_prefix(b"panel_name="))
        {
            Some(b"dsi_k10a_36_02_0a_dsc_vdo") => Self::First,
            Some(b"dsi_k10a_42_02_0b_dsc_vdo") => Self::Second,
            _ => Self::DefaultFirst,
        }
    }

    /// SHA-256 from the matching phone-vendor and built-vendor inventories.
    pub fn digest(self) -> [u8; 32] {
        match self {
            Self::First => [
                0xcf, 0x8, 0x2b, 0x38, 0x83, 0xf2, 0xbc, 0x37, 0xe4, 0x3f, 0xc3, 0x64, 0x17, 0x8f,
                0xe9, 0xfb, 0x7d, 0x5, 0x5e, 0x1b, 0x35, 0xa9, 0x2e, 0xe1, 0x1e, 0xbf, 0x21, 0x95,
                0xc9, 0x78, 0xa9, 0xc6,
            ],
            Self::Second => FW_DIGEST,
            Self::DefaultFirst => [
                0xcb, 0xd6, 0x81, 0x5f, 0x79, 0xcb, 0xac, 0x75, 0x4d, 0xa1, 0x22, 0x95, 0x44, 0x3e,
                0xbc, 0x4f, 0x3, 0x5c, 0xb7, 0x78, 0x64, 0xa4, 0x46, 0x10, 0x9, 0x3c, 0xdc, 0xef,
                0xa2, 0xa4, 0x6, 0xac,
            ],
        }
    }
}

/// Number of Type B contact slots.
pub const SLOTS: usize = 10;
/// Bytes including checksum, excluding SPI command and dummy byte.
pub const BYTES: usize = 65;
const EVENT: u32 = 0x22d00;
const CMD: u32 = EVENT + 0x50;
const BAD_IMAGE: HwError = HwError::Errno(-74);
#[cfg(test)]
const REGIONS: [(u32, u32, u32); 5] = [
    (0x100, 0, 0x124ec),
    (0x180d0, 0x27110, 0x44f8),
    (0, 0x27010, 0x100),
    (0x125ec, 0x124ec, 0xade),
    (0x130ca, 0x20000, 0x8e6),
];

/// One decoded finger. Zero pressure denotes an unused slot.
#[derive(Default, Clone, Copy, Debug, Eq, PartialEq)]
pub struct Slot {
    /// Horizontal pixel.
    pub x: u16,
    /// Vertical pixel.
    pub y: u16,
    /// Contact pressure, capped at 1000.
    pub pressure: u16,
    /// Contact major axis.
    pub width: u8,
}

/// A complete report, indexed by finger ID minus one.
pub type Slots = [Slot; SLOTS];

fn checksum(p: &[u8; BYTES]) -> bool {
    p.iter().fold(0u8, |a, b| a.wrapping_add(*b)) == 0
}

/// Native and extended gesture reports use different ID locations.
pub fn double_click(p: &[u8; BYTES]) -> bool {
    checksum(p) && (p[0] >> 3 == 15 || (p[0] >> 3 == 30 && p[1] == 1 && p[2] == 15))
}

/// Decode atomically so a corrupt report cannot drop valid contacts.
pub fn decode(p: &[u8; BYTES]) -> Option<Slots> {
    if !checksum(p) || (p[0] != 0xff && p[0] >> 3 > SLOTS as u8) {
        return None;
    }
    let mut slots = Slots::default();
    for (i, d) in p.as_chunks::<6>().0.iter().take(SLOTS).enumerate() {
        let id = d[0] >> 3;
        if id == 0 || id > SLOTS as u8 || !matches!(d[0] & 7, 1 | 2) {
            continue;
        }
        let slot = slots.get_mut(usize::from(id - 1))?;
        let x = u16::from(d[1]) * 16 + u16::from(d[3] >> 4);
        let y = u16::from(d[2]) * 16 + u16::from(d[3] & 15);
        if slot.pressure != 0 || x >= 1080 || y >= 2400 {
            return None;
        }
        let upper = match i {
            0 => p[62],
            1 => p[63],
            _ => 0,
        };
        *slot = Slot {
            x,
            y,
            pressure: u16::from_le_bytes([d[5], upper]).clamp(1, 1000),
            width: d[4].max(1),
        };
    }
    Some(slots)
}

/// Marker packets have priority over checksum and slot interpretation.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Report {
    /// Consecutive FD or FE markers.
    Watchdog,
    /// ESD heartbeat.
    Handshake,
    /// Valid double tap.
    Tap,
    /// Proximity event.
    Palm,
    /// Validated slot set.
    Contacts(Slots),
    /// Unrecognized or malformed frame.
    Corrupt,
    /// SPI failure.
    Transport,
}

/// Inspect markers before applying checksums or decoding payloads.
pub fn classify(packet: Option<&[u8; BYTES]>) -> Report {
    let Some(p) = packet else {
        return Report::Transport;
    };
    if p[..6].iter().all(|x| matches!(*x, 0xfd | 0xfe)) {
        return Report::Watchdog;
    }
    if p[..6] == [0x77; 6] {
        return Report::Handshake;
    }
    if double_click(p) {
        return Report::Tap;
    }
    if p[0] >> 3 == 30 && p[1] == 4 && matches!(p[2], 3 | 4) && checksum(p) {
        return Report::Palm;
    }
    decode(p).map_or(Report::Corrupt, Report::Contacts)
}

/// Work requested by the IRQ handler.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(u8)]
pub enum Recovery {
    #[default]
    /// No recovery required.
    None,
    /// Verify health without unconditional reset.
    Check,
    /// Consecutive FD or FE markers.
    Watchdog,
    /// Invalid IRQ budget exceeded.
    Storm,
    /// Stay masked until powered ON.
    Quarantine,
    /// The normal report stream stopped after the initial ESD marker.
    Silent,
}

/// Non-sliding invalid-IRQ window, independent of the ESD heartbeat.
#[derive(Default)]
pub struct Guard {
    settle: u64,
    window: u64,
    invalid: u16,
    wdt: u8,
    /// Next active ESD deadline. Never armed by a gesture IRQ.
    pub heartbeat_deadline: u64,
    /// Recovery requests in this blank.
    pub attempts: u8,
    /// Malformed or marker IRQs since wake.
    pub invalid_total: u64,
    next_check: u64,
    // Keep the active retry budget across an IRQ-initiated upload. A real
    // display resume and the blank gesture budget are independent.
    active_until: u64,
    active_reloads: u8,
}
impl Guard {
    /// Start the grace period without resetting the blank budget.
    pub fn entered(&mut self, now: u64) {
        self.heartbeat_deadline = 0;
        self.settle = now.saturating_add(600);
        self.window = now;
        self.invalid = 0;
        self.wdt = 0;
    }

    /// Consume a classified IRQ with a monotonic millisecond timestamp.
    pub fn observe(&mut self, now: u64, gesture: bool, report: Report) -> Recovery {
        // Match 4.14: a 77 marker arms the check, normal reports renew it.
        if !gesture
            && (report == Report::Handshake
                || (self.heartbeat_deadline != 0
                    && matches!(report, Report::Contacts(_) | Report::Palm)))
        {
            self.heartbeat_deadline = now.saturating_add(1501);
        }
        let grace = gesture && now < self.settle;
        self.wdt = if report == Report::Watchdog && !grace {
            self.wdt.saturating_add(1)
        } else {
            0
        };
        if matches!(report, Report::Tap | Report::Contacts(_))
            || (!gesture && report == Report::Palm)
        {
            return Recovery::None;
        }
        self.invalid_total = self.invalid_total.saturating_add(1);
        if now.saturating_sub(self.window) >= 250 || (!grace && self.window < self.settle) {
            self.invalid = 0;
            self.window = now;
        }
        self.invalid = self.invalid.saturating_add(1);
        let reason = if self.wdt >= 11 {
            Recovery::Watchdog
        } else if self.invalid >= if grace { 96 } else { 32 } {
            Recovery::Storm
        } else if !gesture
            && !matches!(report, Report::Handshake | Report::Watchdog)
            && self.invalid >= 4
            && now >= self.next_check
        {
            self.next_check = now.saturating_add(1500);
            return Recovery::Check;
        } else {
            return Recovery::None;
        };
        if gesture {
            if self.attempts >= 2 {
                return Recovery::Quarantine;
            }
            self.attempts += 1;
        }
        reason
    }

    /// Count actual active-mode reuploads, including failed health checks.
    /// Successful checks never consume this budget.
    pub fn allow_active_reload(&mut self, now: u64) -> bool {
        if now >= self.active_until {
            self.active_until = now.saturating_add(10_000);
            self.active_reloads = 0;
        }
        if self.active_reloads >= 2 {
            return false;
        }
        self.active_reloads += 1;
        true
    }
}

/// Work required by a serialized panel notification.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Transition {
    /// Already in the requested state, or SPI resume is pending.
    Idle,
    /// Release all slots before putting the controller to sleep.
    Blank,
    /// Reload the controller on the wake workqueue.
    Reload,
}

/// Controller mode, independent of the parent SPI master's PM state.
#[repr(u8)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum PanelMode {
    /// Normal touch reports. Zero for the shell's zeroed probe allocation.
    #[default]
    Active,
    /// Gesture reports with IRQ wake armed.
    GestureWake,
    /// No reports until firmware has been reloaded.
    DeepSleep,
}

/// Display policy, independent of system sleep. Failed reloads remain retryable.
#[derive(Default)]
pub struct Display {
    settings: Settings,
    /// Last valid frame.
    pub slots: Slots,
    /// Current controller mode.
    pub mode: PanelMode,
    /// The parent SPI master may be asleep.
    pub pm_suspended: bool,
    /// An IRQ arrived before the master resumed.
    pub pending_irq: bool,
    /// Latest desired panel state.
    pub on: bool,
    /// Serial supplied by the display service.
    pub generation: u64,
    /// An ON has not yet passed validation.
    pub verify_pending: bool,
    /// Pending action independent of display state.
    pub recovery: Recovery,
    /// Panel explicitly confirmed retained touch bias.
    pub retained: bool,
    /// No further interrupt or worker submissions.
    pub stopping: bool,
    /// Rate and watchdog counters.
    pub guard: Guard,
}
impl Display {
    /// Apply the latest display request while holding the I/O lock.
    pub fn display(&mut self, on: bool) -> Transition {
        self.on = on;
        self.verify_pending = on;
        if on {
            self.retained = false;
        } else if self.mode == PanelMode::Active {
            self.recovery = Recovery::None;
            self.pending_irq = false;
        }
        if !on && self.mode == PanelMode::Active {
            self.slots = Slots::default();
            self.mode = PanelMode::DeepSleep;
            Transition::Blank
        } else if self.needs_reload() {
            Transition::Reload
        } else {
            Transition::Idle
        }
    }

    /// Recheck at execution time in case system sleep overtook the worker.
    pub fn needs_reload(&self) -> bool {
        !self.stopping
            && !self.pm_suspended
            && if self.on {
                self.verify_pending
                    || (self.recovery != Recovery::Quarantine
                        && (self.mode != PanelMode::Active || self.recovery != Recovery::None))
            } else {
                self.retained
                    && self.mode == PanelMode::GestureWake
                    && matches!(self.recovery, Recovery::Storm | Recovery::Watchdog)
            }
    }

    /// A delayed callback can outlive a blank or a reload. Ignore stale
    /// deadlines and never replace a stronger recovery already in flight.
    pub fn check_heartbeat(&mut self, now: u64) -> Option<u32> {
        let deadline = self.guard.heartbeat_deadline;
        if !self.on
            || self.pm_suspended
            || self.stopping
            || self.mode != PanelMode::Active
            || self.recovery != Recovery::None
            || deadline == 0
        {
            return None;
        }
        if now < deadline {
            return Some(deadline.saturating_sub(now).min(1501) as u32);
        }
        self.guard.heartbeat_deadline = 0;
        self.recovery = Recovery::Silent;
        None
    }

    /// Only healthy unmasked Active panels may skip upload.
    pub fn can_verify(&self, ready: bool, masked: bool) -> bool {
        self.on
            && self.mode == PanelMode::Active
            && ready
            && !masked
            && matches!(self.recovery, Recovery::None | Recovery::Check)
    }

    /// Acknowledge a successful check or recovery.
    pub fn verified(&mut self) {
        self.verify_pending = false;
        self.recovery = Recovery::None;
    }

    /// Reject a stale or suspended sleep request.
    pub fn can_blank(&self, generation: u64) -> bool {
        !self.stopping && !self.pm_suspended && !self.on && self.generation == generation
    }

    /// Exit gesture mode even when firmware reload fails.
    pub fn resumed(&mut self, success: bool) {
        if success {
            let mut next = Guard::default();
            if self.on && self.recovery != Recovery::None && self.recovery != Recovery::Quarantine {
                next.active_until = self.guard.active_until;
                next.active_reloads = self.guard.active_reloads;
            }
            self.verified();
            self.guard = next;
        }
        self.mode = if success {
            PanelMode::Active
        } else {
            PanelMode::DeepSleep
        };
    }
    /// Preserve an edge while SPI is unavailable.
    pub fn accept_irq(&mut self) -> bool {
        if self.stopping || self.recovery == Recovery::Quarantine {
            return false;
        }
        if self.pm_suspended {
            self.pending_irq = true;
            return false;
        }
        self.mode != PanelMode::DeepSleep
    }
}

/// Translate Xiaomi touch feature values into Novatek host commands.
pub fn command(mode: usize, val: i32) -> Option<[u8; 2]> {
    Some(match mode {
        2 => [0x71, val.clamp(0, 2) as u8],
        3 => [0x70, val.clamp(0, 2) as u8],
        7 => [0x72, val.clamp(0, 3) as u8],
        8 => [
            match val {
                1 => 0xbc,
                3 => 0xbb,
                _ => 0xba,
            },
            0,
        ],
        11 => [if val == 0 { 0x76 } else { 0x75 }, 0],
        _ => return None,
    })
}

/// Only the supported NT36672C trims share this SRAM layout.
pub fn supported(id: [u8; 6]) -> bool {
    matches!(id, [0x0c..=0x0e | 0x20, _, _, 0x72, 0x66, 3])
}

fn region(data: &[u8], offset: usize, len: usize) -> HwResult<&[u8]> {
    data.get(offset..offset.checked_add(len).ok_or(BAD_IMAGE)?)
        .ok_or(BAD_IMAGE)
}

// The pinned images need not use identical SRAM offsets. Stock
// nvt_bin_header_parser encodes inclusive sizes and skips reserved entries.
fn partitions(fw: &[u8], mut visit: impl FnMut(u32, &[u8]) -> HwResult) -> HwResult {
    fn word(data: &[u8], off: usize) -> HwResult<u32> {
        Ok(u32::from_le_bytes(
            region(data, off, 4)?.try_into().map_err(|_| BAD_IMAGE)?,
        ))
    }
    let header = word(fw, 0)? as usize;
    if !(0x30..=0x1000).contains(&header) || header & 15 != 0 {
        return Err(BAD_IMAGE);
    }
    let mut upload = |src: u32, addr: u32, size: u32| {
        let len = size.checked_add(1).ok_or(BAD_IMAGE)?;
        if addr.checked_add(len).ok_or(BAD_IMAGE)? > 0x3f000 {
            return Err(BAD_IMAGE);
        }
        visit(addr, region(fw, src as usize, len as usize)?)
    };
    for entry in region(fw, 0, 24)?.as_chunks::<12>().0 {
        let size = word(entry, 8)?;
        if size == 0 {
            return Err(BAD_IMAGE);
        }
        upload(word(entry, 0)?, word(entry, 4)?, size)?;
    }
    let flags = word(fw, 0x28)?;
    let count = if flags & 16 != 0 { flags & 15 } else { 0 };
    let info = region(fw, 0x30, header.saturating_sub(0x30))?;
    let overlays = region(fw, word(fw, 12)? as usize, count as usize * 16)?;
    for entry in info
        .as_chunks::<16>()
        .0
        .iter()
        .chain(overlays.as_chunks::<16>().0)
    {
        let size = word(entry, 4)?;
        if size != 0 {
            upload(word(entry, 8)?, word(entry, 0)?, size)?;
        }
    }
    Ok(())
}

/// HW CRC v2 calculates the CRC. Only ILM is immutable after reset.
pub fn verify_ilm(fw: &[u8], actual: [u8; 4]) -> HwResult {
    if region(fw, 24, 4)? == actual {
        Ok(())
    } else {
        Err(BAD_IMAGE)
    }
}

/// A page select and a page-bounded write each start on a word boundary.
/// Padding is never clocked out. MT6893 uses FIFO for the 3-byte command
/// and TX DMA for aligned transfers over 32 bytes (spi-mt65xx.c:665-777).
#[repr(C, align(4))]
struct FwPage {
    select: [u8; 3],
    change_page: bool,
    tx: [u8; 129],
    len: u8,
}

const BATCH_PAGES: usize = 16;
const _: () = assert!(core::mem::offset_of!(FwPage, tx) == 4);

/// Reusable zero-initialized staging area. Allocate in place off the kernel stack.
#[repr(C)]
pub struct FwBatch {
    pages: [FwPage; BATCH_PAGES],
    count: usize,
}

impl FwBatch {
    /// Maximum number of independent CS assertions in one SPI message.
    pub const TRANSFERS: usize = 2 * BATCH_PAGES;

    /// Ordered wire bytes. Each slice needs its own chip-select pulse.
    pub fn transfers(&self) -> impl Iterator<Item = &[u8]> {
        self.pages.iter().take(self.count).flat_map(|page| {
            let select = page.change_page.then_some(page.select.as_slice());
            let tx = page.tx.get(..usize::from(page.len)).unwrap_or_default();
            select.into_iter().chain(core::iter::once(tx))
        })
    }
}

fn page_select(addr: u32) -> [u8; 3] {
    [0xff, (addr >> 15) as u8, (addr >> 7) as u8]
}

fn write_command(addr: u32) -> u8 {
    0x80 | (addr as u8 & 127)
}

/// Per-binding policy for buses with an SRAM batch writer.
pub trait BatchBus: SpiBus + Delay {
    /// Whether this binding may still submit batches.
    fn batch_enabled(&self) -> bool;
    /// Permanently use full-duplex transfers for this binding.
    fn disable_batch(&mut self);
    /// Record the first failure before reset overwrites the boot registers.
    fn failed_start(&self, _chip: &Controller) {}
}

/// XDATA page cache for a single serialized SPI endpoint.
pub struct Controller {
    page: u32,
    /// Cached image selected by panel identity.
    pub firmware: Firmware,
    /// Last product ID, diagnostic only.
    pub pid: [u8; 2],
    /// Boot CRC latch, freshness unknown.
    pub crc_flags: u8,
    /// Expected ILM and DLM CRC registers.
    pub golden: [u8; 8],
    /// Observed CRC registers.
    pub results: [u8; 8],
    /// Last boot stage, zero after success.
    pub stage: u8,
    /// Last reset status.
    pub reset_state: u8,
}
impl Default for Controller {
    fn default() -> Self {
        Self {
            page: u32::MAX,
            firmware: Firmware::Second,
            pid: [0; 2],
            crc_flags: 0,
            golden: [0; 8],
            results: [0; 8],
            stage: 0,
            reset_state: 0,
        }
    }
}

impl Controller {
    fn select(&mut self, bus: &mut impl SpiBus, addr: u32) -> HwResult {
        let page = addr >> 7;
        if page != self.page {
            self.page = u32::MAX;
            bus.transfer(&page_select(addr), &mut [0; 3])?;
            self.page = page;
        }
        Ok(())
    }

    fn write(&mut self, bus: &mut impl SpiBus, addr: u32, data: &[u8]) -> HwResult {
        if data.is_empty() || data.len() > 128 {
            return Err(HwError::Invalid);
        }
        self.select(bus, addr)?;
        let mut tx = [0u8; 129];
        let n = data.len() + 1;
        tx[0] = write_command(addr);
        tx[1..n].copy_from_slice(data);
        let result = bus.transfer(&tx[..n], &mut [0; 129][..n]);
        if result.is_err() || (addr == 0x3f0fe && data == [0x69]) {
            self.page = u32::MAX
        }
        result
    }

    fn read(&mut self, bus: &mut impl SpiBus, addr: u32, out: &mut [u8]) -> HwResult {
        if out.is_empty() || out.len() > BYTES {
            return Err(HwError::Invalid);
        }
        self.select(bus, addr)?;
        let mut tx = [0; BYTES + 2];
        let mut rx = [0; BYTES + 2];
        let n = out.len() + 2;
        tx[0] = addr as u8 & 127;
        if let Err(e) = bus.transfer(&tx[..n], &mut rx[..n]) {
            self.page = u32::MAX;
            return Err(e);
        }
        out.copy_from_slice(&rx[2..n]);
        Ok(())
    }

    fn reset(&mut self, bus: &mut (impl SpiBus + Delay)) -> HwResult {
        self.write(bus, 0x3f0fe, &[0x69])?;
        bus.delay_us(6000);
        self.write(bus, 0x3f310, &[0])
    }

    /// Reset the engineering interface before a bounded firmware retry.
    pub fn engineering_reset(&mut self, bus: &mut (impl SpiBus + Delay)) -> HwResult {
        self.page = u32::MAX;
        self.write(bus, 0x7fff80, &[0x5a])?;
        bus.delay_us(12000);
        Ok(())
    }

    /// Check trim before exposing input to userspace.
    pub fn identify(&mut self, bus: &mut (impl SpiBus + Delay)) -> HwResult {
        self.engineering_reset(bus)?;
        let mut id = [0; 6];
        for attempt in 0..3 {
            if attempt != 0 {
                bus.delay_us(30000)
            }
            self.reset(bus)?;
            self.read(bus, 0x3f004, &mut id)?;
            if supported(id) {
                return Ok(());
            }
        }
        Err(HwError::NoDev)
    }

    /// Read a full packet under one chip select.
    pub fn packet(&mut self, bus: &mut impl SpiBus) -> HwResult<[u8; BYTES]> {
        let mut p = [0; BYTES];
        self.read(bus, EVENT, &mut p)?;
        Ok(p)
    }

    /// Select EVENT even after an out-of-band reset.
    pub fn event(&mut self, bus: &mut impl SpiBus) -> HwResult {
        self.page = u32::MAX;
        self.select(bus, EVENT)
    }

    fn reset_ok(&mut self, bus: &mut impl SpiBus) -> HwResult {
        self.event(bus)?;
        let mut state = [0];
        self.read(bus, EVENT + 0x60, &mut state)?;
        self.reset_state = state[0];
        if (0xa1..=0xaf).contains(&state[0]) {
            Ok(())
        } else {
            Err(BAD_IMAGE)
        }
    }

    fn info(&mut self, bus: &mut impl SpiBus) -> HwResult {
        let mut info = [0; 4];
        self.read(bus, EVENT + 0x78, &mut info)?;
        if info[0] ^ info[1] != 255
            || info[2..] != [16, 36]
            || (self.firmware == Firmware::Second && info[0] != 11)
        {
            return Err(BAD_IMAGE);
        }
        Ok(())
    }

    /// A cached page does not survive an external panel reset.
    pub fn verify(&mut self, bus: &mut impl SpiBus) -> HwResult {
        self.reset_ok(bus)?;
        self.info(bus)
    }

    /// Called only after the threaded IRQ is drained. Caller owns rollback.
    pub fn gesture(
        &mut self,
        bus: &mut (impl SpiBus + Delay),
        arm: impl FnOnce() -> HwResult,
    ) -> HwResult {
        bus.delay_us(10000);
        self.reset_ok(bus)?;
        self.write(bus, CMD, &[0x13])?;
        arm()?;
        bus.delay_us(10000);
        self.read(bus, CMD, &mut [0; 2])?;
        bus.delay_us(10000);
        self.event(bus)?;
        bus.delay_us(50000);
        Ok(())
    }

    /// Arm LPWG or enter deep sleep.
    pub fn sleep(&mut self, bus: &mut impl SpiBus, gesture: bool) -> HwResult {
        self.page = u32::MAX;
        self.write(bus, CMD, &[if gesture { 0x13 } else { 0x11 }])
    }

    /// Set a supported Xiaomi feature.
    pub fn set_mode(&mut self, bus: &mut impl SpiBus, mode: usize, val: i32) -> HwResult {
        let cmd = command(mode, val).ok_or(HwError::Errno(-95))?;
        self.write(bus, CMD, &cmd)
    }

    /// Stock pocket/palm switch uses a single command byte, no argument.
    pub fn set_palm(&mut self, bus: &mut impl SpiBus, enabled: bool) -> HwResult {
        self.write(bus, CMD, &[if enabled { 0x73 } else { 0x74 }])
    }

    /// Reset, upload page-bounded SRAM regions and start hardware CRC v2.
    pub fn start(&mut self, bus: &mut (impl SpiBus + Delay), fw: &[u8]) -> HwResult {
        self.start_with(bus, fw, |chip, bus, mut addr, mut bytes| {
            while !bytes.is_empty() {
                let n = bytes.len().min(128 - (addr as usize & 127));
                let (chunk, rest) = bytes.split_at(n);
                chip.write(bus, addr, chunk)?;
                bytes = rest;
                addr = addr.checked_add(n as u32).ok_or(HwError::Range)?;
            }
            Ok(())
        })
    }

    /// Batch SRAM writes until the first failed start involving a batch.
    /// Even a complete SPI message does not guarantee the panel accepted it.
    pub fn start_batched<B: BatchBus>(
        &mut self,
        bus: &mut B,
        fw: &[u8],
        batch: &mut FwBatch,
        mut submit: impl FnMut(&mut B, &FwBatch) -> HwResult,
    ) -> HwResult {
        if !bus.batch_enabled() {
            return self.start(bus, fw);
        }
        let mut attempted = false;
        let result = self.start_with(bus, fw, |chip, bus, mut addr, mut bytes| {
            while !bytes.is_empty() {
                let mut page = core::mem::replace(&mut chip.page, u32::MAX);
                batch.count = 0;
                for (index, slot) in batch.pages.iter_mut().enumerate() {
                    if bytes.is_empty() {
                        break;
                    }
                    slot.change_page = page != addr >> 7;
                    slot.select = page_select(addr);
                    page = addr >> 7;
                    let n = bytes.len().min(128 - (addr as usize & 127));
                    let (chunk, rest) = bytes.split_at_checked(n).ok_or(HwError::Range)?;
                    slot.tx[0] = write_command(addr);
                    slot.tx
                        .get_mut(1..=n)
                        .ok_or(HwError::Range)?
                        .copy_from_slice(chunk);
                    slot.len = (n + 1) as u8;
                    batch.count = index.saturating_add(1);
                    bytes = rest;
                    addr = addr.checked_add(n as u32).ok_or(HwError::Range)?;
                }
                attempted = true;
                submit(bus, batch)?;
                chip.page = page;
            }
            Ok(())
        });
        if attempted && result.is_err() {
            // The committed prefix is unknown. Restart once from reset, even
            // if the first sign of failure was the ready poll or ILM CRC.
            bus.failed_start(self);
            bus.disable_batch();
            self.engineering_reset(bus)?;
            return self.start(bus, fw);
        }
        result
    }

    fn start_with<B: SpiBus + Delay>(
        &mut self,
        bus: &mut B,
        fw: &[u8],
        mut upload: impl FnMut(&mut Self, &mut B, u32, &[u8]) -> HwResult,
    ) -> HwResult {
        // Reject any malformed region before resetting a working panel.
        partitions(fw, |_, _| Ok(()))?;
        self.stage = 1;
        self.page = u32::MAX;
        self.reset(bus)?;
        self.stage = 2;
        partitions(fw, |addr, bytes| upload(self, bus, addr, bytes))?;
        for (i, len_reg) in [0x3f118, 0x3f130].into_iter().enumerate() {
            let off = i as u32 * 4;
            self.write(bus, 0x3f128 + off, region(fw, i * 12 + 4, 3)?)?;
            self.write(bus, len_reg, region(fw, i * 12 + 8, 3)?)?;
            self.write(bus, 0x3f100 + off, region(fw, 24 + i * 4, 4)?)?;
        }
        let mut state = [0];
        self.read(bus, 0x3f30e, &mut state)?;
        self.write(bus, 0x3f30e, &[state[0] | 0x80])?;
        self.write(bus, EVENT + 0x60, &[0])?;
        self.write(bus, CMD, &[0xae])?;
        self.write(bus, 0x3f10d, &[1])?;
        self.stage = 3;
        for _ in 0..60 {
            bus.delay_us(10000);
            self.read(bus, EVENT + 0x60, &mut state)?;
            self.reset_state = state[0];
            if (0xa1..=0xaf).contains(&state[0]) {
                self.stage = 4;
                // DLM is mutable after boot. Capture the latch for diagnosis
                // without using a potentially late DLM value for acceptance.
                let mut results = [0; 8];
                if crate::TRACE_TOUCH_BOOT {
                    let mut flags = [0];
                    let mut golden = [0; 8];
                    self.read(bus, 0x3f133, &mut flags)?;
                    self.read(bus, 0x3f100, &mut golden)?;
                    self.read(bus, 0x3f120, &mut results)?;
                    self.crc_flags = flags[0];
                    self.golden = golden;
                    self.results = results;
                } else {
                    self.read(bus, 0x3f120, &mut results[..4])?;
                }
                verify_ilm(fw, [results[0], results[1], results[2], results[3]])?;
                self.stage = 5;
                self.info(bus)?;
                let mut pid = [0; 2];
                self.read(bus, EVENT + 0x9a, &mut pid)?;
                self.pid = pid;
                self.stage = 6;
                self.event(bus)?;
                self.packet(bus)?;
                self.stage = 0;
                return Ok(());
            }
        }
        Err(HwError::Timeout)
    }
}

/// Stock sysfs names and modes. The two 0644 status files have no store
/// callback in xiaomi_touch.c. Their values come from the display and driver.
pub const ATTRS: [(&core::ffi::CStr, u16); 21] = [
    (c"touch_vendor", 0o444),
    (c"panel_vendor", 0o444),
    (c"panel_display", 0o444),
    (c"panel_color", 0o444),
    (c"palm_sensor", 0o664),
    (c"prox_sensor", 0o664),
    (c"suspend_state", 0o644),
    (c"clicktouch_raw", 0o664),
    (c"enable_touch_raw", 0o664),
    (c"enable_touch_delta", 0o664),
    (c"update_rawdata", 0o644),
    (c"touch_thp_tx_num", 0o444),
    (c"touch_thp_rx_num", 0o444),
    (c"touch_thp_x_resolution", 0o444),
    (c"touch_thp_y_resolution", 0o444),
    (c"touch_thp_downthd", 0o664),
    (c"touch_thp_upthd", 0o664),
    (c"touch_thp_movethd", 0o664),
    (c"touch_thp_islandthd", 0o664),
    (c"touch_thp_smooth", 0o664),
    (c"touch_thp_noisefilter", 0o664),
];

/// Vendor IDs are single bytes without a trailing newline.
#[derive(Debug, PartialEq, Eq)]
pub enum Reading {
    /// Raw vendor or panel identifier.
    Id(u8),
    /// Decimal value followed by a newline.
    Number(i32),
}

#[derive(Default)]
struct Settings {
    palm_enabled: bool,
    palm_detected: bool,
    prox: i32,
    raw: i32,
    delta: i32,
    down: i32,
    up: i32,
    movement: i32,
    island: i32,
    smooth: i32,
    noise: i32,
}

impl Display {
    /// Requested detector state is distinct from the last sensor report.
    pub fn palm_enabled(&self) -> bool {
        self.settings.palm_enabled
    }

    /// Commit only after an active controller accepts the command. A blank
    /// panel always reloads before becoming active again.
    pub fn configure_palm(
        &mut self,
        input: &[u8],
        send: impl FnOnce(bool) -> HwResult,
    ) -> HwResult<bool> {
        let [value] = crate::hw_traits::sysfs_numbers(input)?;
        let enabled = match value {
            0 => false,
            1 => true,
            _ => return Err(HwError::Invalid),
        };
        if self.mode == PanelMode::Active {
            if self.pm_suspended {
                return Err(HwError::Again);
            }
            send(enabled)?;
        }
        self.settings.palm_enabled = enabled;
        Ok(!enabled && self.clear_palm())
    }

    /// Notify only on a change in the sensor value.
    pub fn clear_palm(&mut self) -> bool {
        core::mem::take(&mut self.settings.palm_detected)
    }

    /// Consume a checksummed Novatek protocol-page 4 event.
    pub fn palm_event(&mut self, packet: &[u8; BYTES]) -> Option<bool> {
        if !self.palm_enabled() || packet[0] >> 3 != 30 || packet[1] != 4 || !checksum(packet) {
            return None;
        }
        let detected = match packet[2] {
            3 => true,
            4 => false,
            _ => return None,
        };
        Some(core::mem::replace(&mut self.settings.palm_detected, detected) != detected)
    }

    /// Always return a snapshot. In particular prox_sensor never waits for an IRQ.
    pub fn read_attr(&self, name: &[u8]) -> HwResult<Reading> {
        use Reading::*;
        let s = &self.settings;
        Ok(match name {
            b"touch_vendor" => Id(b'4'),
            b"panel_display" | b"panel_vendor" => Id(b'B'),
            b"panel_color" => Id(b'2'),
            b"touch_thp_tx_num" => Number(18),
            b"touch_thp_rx_num" => Number(32),
            b"touch_thp_x_resolution" => Number(1080),
            b"touch_thp_y_resolution" => Number(2400),
            b"suspend_state" => Number(i32::from(!self.on)),
            b"clicktouch_raw" | b"update_rawdata" => Number(1),
            b"palm_sensor" => Number(i32::from(s.palm_detected)),
            b"prox_sensor" => Number(s.prox),
            b"enable_touch_raw" => Number(s.raw),
            b"enable_touch_delta" => Number(s.delta),
            b"touch_thp_downthd" => Number(s.down),
            b"touch_thp_upthd" => Number(s.up),
            b"touch_thp_movethd" => Number(s.movement),
            b"touch_thp_islandthd" => Number(s.island),
            b"touch_thp_smooth" => Number(s.smooth),
            b"touch_thp_noisefilter" => Number(s.noise),
            _ => return Err(HwError::Invalid),
        })
    }

    /// Return whether the kernel should notify pollers. clicktouch_raw is a
    /// trigger with a constant ready value, as on the stock device.
    pub fn write_attr(&mut self, name: &[u8], input: &[u8]) -> HwResult<bool> {
        let [value] = crate::hw_traits::sysfs_numbers(input)?;
        if value < 0 {
            return Err(HwError::Invalid);
        }
        let s = &mut self.settings;
        let slot = match name {
            b"clicktouch_raw" => return Ok(true),
            b"prox_sensor" if value <= 1 => &mut s.prox,
            b"enable_touch_raw" if value <= 1 => &mut s.raw,
            b"enable_touch_delta" if value <= 1 => &mut s.delta,
            b"touch_thp_downthd" => &mut s.down,
            b"touch_thp_upthd" => &mut s.up,
            b"touch_thp_movethd" => &mut s.movement,
            b"touch_thp_islandthd" => &mut s.island,
            b"touch_thp_smooth" => &mut s.smooth,
            b"touch_thp_noisefilter" => &mut s.noise,
            _ => return Err(HwError::Invalid),
        };
        Ok(core::mem::replace(slot, value) != value)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stock_attributes_track_display_and_notify_on_changes() {
        use Reading::*;
        let mut d = Display::default();
        d.display(true);
        assert_eq!(d.read_attr(b"suspend_state"), Ok(Number(0)));
        d.display(false);
        assert_eq!(d.read_attr(b"suspend_state"), Ok(Number(1)));
        assert_eq!(d.read_attr(b"touch_vendor"), Ok(Id(b'4')));
        assert_eq!(d.read_attr(b"panel_display"), Ok(Id(b'B')));
        assert_eq!(d.read_attr(b"panel_color"), Ok(Id(b'2')));
        for (name, mode) in ATTRS {
            let n = name.to_bytes();
            assert!(d.read_attr(n).is_ok());
            if mode != 0o664 {
                assert!(d.write_attr(n, b"1").is_err());
            } else if n == b"palm_sensor" {
                assert_eq!(d.configure_palm(b"1", |_| Ok(())), Ok(false));
                assert_eq!(d.read_attr(n), Ok(Number(0)));
            } else if n == b"clicktouch_raw" {
                assert_eq!(d.write_attr(n, b"1"), Ok(true));
            } else {
                let (input, value) = if n.starts_with(b"touch_thp") {
                    (b"25".as_slice(), 25)
                } else {
                    (b"1\n".as_slice(), 1)
                };
                assert_eq!(d.read_attr(n), Ok(Number(0)));
                assert_eq!(d.write_attr(n, input), Ok(true));
                assert_eq!(d.write_attr(n, input), Ok(false));
                assert_eq!(d.read_attr(n), Ok(Number(value)));
            }
        }
        for bad in [
            b"".as_slice(),
            b"2",
            b"-1",
            b"1 0",
            b"2147483648",
            b"1\0",
            &[b' '; 129],
        ] {
            assert_eq!(d.write_attr(b"prox_sensor", bad), Err(HwError::Invalid));
            assert_eq!(d.read_attr(b"prox_sensor"), Ok(Number(1)));
        }
    }
    use crate::mock::MockSpi;
    use std::vec;

    fn seal(mut frame: [u8; BYTES]) -> [u8; BYTES] {
        frame[64] = frame[..64].iter().fold(0u8, |x, b| x.wrapping_sub(*b));
        frame
    }

    #[test]
    fn trim_whitelist() {
        for id in 0..=255 {
            assert_eq!(
                supported([id, 1, 2, 0x72, 0x66, 3]),
                [12, 13, 14, 32].contains(&id)
            )
        }
        for pos in 3..6 {
            let mut id = [12, 0, 0, 0x72, 0x66, 3];
            id[pos] ^= 1;
            assert!(!supported(id))
        }
    }

    #[test]
    fn ilm_only() {
        let mut fw = [0; 32];
        fw[24..28].copy_from_slice(&0x12345678u32.to_le_bytes());
        fw[28..].fill(0xff);
        assert_eq!(verify_ilm(&fw, [0x78, 0x56, 0x34, 0x12]), Ok(()));
        assert_eq!(verify_ilm(&fw, [0xff; 4]), Err(BAD_IMAGE));
        assert_eq!(verify_ilm(&fw[..27], [0; 4]), Err(BAD_IMAGE));
    }

    #[test]
    fn reset_invalidates_even_same_page() {
        let mut c = Controller::default();
        let mut bus = MockSpi::default();
        bus.replies.extend([3, 2, 2, 3, 2].map(|n| Ok(vec![0; n])));
        for v in [1, 0x69, 2] {
            c.write(&mut bus, 0x3f0fe, &[v]).unwrap()
        }
        assert_eq!(
            bus.log,
            [
                vec![255, 7, 225],
                vec![254, 1],
                vec![254, 105],
                vec![255, 7, 225],
                vec![254, 2]
            ]
        );
        assert!(c.select(&mut bus, EVENT).is_err());
        assert_eq!(c.page, u32::MAX);
    }

    #[test]
    fn single_full_duplex_frame() {
        let mut c = Controller::default();
        let mut bus = MockSpi::default();
        let mut rx = vec![7; 67];
        rx[2] = 9;
        bus.replies.extend([Ok(vec![0; 3]), Ok(rx)]);
        assert_eq!(c.packet(&mut bus).unwrap()[0], 9);
        assert_eq!(bus.log, [vec![255, 4, 90], vec![0; 67]]);
    }

    #[test]
    fn pressure_and_slot_order() {
        let mut p = [0; BYTES];
        p[..12].copy_from_slice(&[81, 67, 149, 0x7f, 0, 1, 10, 1, 2, 0x34, 5, 6]);
        p[62] = 4;
        p[63] = 1;
        let slots = decode(&seal(p)).unwrap();
        assert_eq!(
            slots[9],
            Slot {
                x: 1079,
                y: 2399,
                width: 1,
                pressure: 1000
            }
        );
        assert_eq!(
            slots[0],
            Slot {
                x: 19,
                y: 36,
                width: 5,
                pressure: 262
            }
        );
        assert_eq!(slots[1].pressure, 0);
        assert_eq!(decode(&[0; BYTES]), Some(Slots::default()));
    }

    #[test]
    fn reject_duplicates_overflow_bad_checksum_and_gestures() {
        let mut p = [0; BYTES];
        p[0] = 9;
        assert!(decode(&p).is_none());
        p[6] = 10;
        assert!(decode(&seal(p)).is_none());
        p[6] = 0;
        p[1] = 68;
        assert!(decode(&seal(p)).is_none());
        p[1] = 0;
        p[2] = 150;
        assert!(decode(&seal(p)).is_none());
        for head in [[120, 0, 0], [240, 1, 15]] {
            p[..3].copy_from_slice(&head);
            assert!(decode(&seal(p)).is_none());
            assert!(double_click(&seal(p)));
            let mut bad = seal(p);
            bad[64] ^= 1;
            assert!(!double_click(&bad));
        }
    }

    #[test]
    fn dt2w_blank_release_defer_irq_and_resume() {
        let mut d = Display {
            on: true,
            ..Display::default()
        };
        let mut p = [0; BYTES];
        p[0] = 9;
        d.slots = decode(&seal(p)).unwrap();
        assert_eq!(d.slots[0].pressure, 1);
        assert_eq!(d.display(false), Transition::Blank);
        assert_eq!(d.slots, Slots::default());
        assert!(!d.accept_irq());
        d.mode = PanelMode::GestureWake;
        d.pm_suspended = true;
        assert!(!d.accept_irq());
        assert!(d.pending_irq);
        assert_eq!(d.display(true), Transition::Idle);
        assert!(!d.needs_reload());
        d.pm_suspended = false;
        assert!(d.accept_irq());
        assert_eq!(d.display(true), Transition::Reload);
        d.resumed(false);
        assert_eq!(d.mode, PanelMode::DeepSleep);
        assert!(d.needs_reload() && !d.accept_irq());
        d.resumed(true);
        assert!(d.mode == PanelMode::Active && d.accept_irq());
        assert_eq!(d.display(false), Transition::Blank);
        d.mode = PanelMode::GestureWake;
        assert_eq!(d.display(true), Transition::Reload);
        d.resumed(true);
        assert!(d.mode == PanelMode::Active && d.accept_irq());
    }

    #[derive(Default)]
    struct BootBus {
        spi: MockSpi,
        delay: crate::mock::MockDelay,
        ready: bool,
        batch_fault: Option<HwError>,
        disabled_at: Option<usize>,
        page: u32,
        writes: std::vec::Vec<(u32, std::vec::Vec<u8>)>,
    }
    impl Delay for BootBus {
        fn delay_us(&mut self, us: u32) {
            self.delay.delay_us(us)
        }
    }
    impl BatchBus for BootBus {
        fn batch_enabled(&self) -> bool {
            self.disabled_at.is_none()
        }

        fn disable_batch(&mut self) {
            assert!(self.batch_enabled());
            self.disabled_at = Some(self.spi.log.len());
        }
    }
    impl SpiBus for BootBus {
        fn transfer(&mut self, tx: &[u8], rx: &mut [u8]) -> HwResult {
            let mut reply = vec![0; tx.len()];
            let addr = self.page | u32::from(tx[0] & 127);
            if tx[0] == 0xff && tx.len() == 3 {
                self.page = u32::from(u16::from_be_bytes([tx[1], tx[2]])) << 7;
            } else if tx[0] & 128 != 0 {
                assert!(usize::from(tx[0] & 127) + tx.len() - 1 <= 128);
                if addr == 0x3f0fe && tx[1..] == [0x69] && !self.batch_enabled() {
                    self.batch_fault = None;
                }
                self.writes.push((addr, tx[1..].to_vec()));
            } else {
                match addr {
                    0x3f30e => reply[2] = 3,
                    0x22d60 if self.batch_fault == Some(HwError::Timeout) => reply[2] = 0x80,
                    0x22d60 => reply[2] = if self.ready { 0xa1 } else { 0x80 },
                    0x3f120 if self.batch_fault == Some(BAD_IMAGE) => reply[2..].fill(0xff),
                    0x3f120 => reply[2..6].copy_from_slice(&[1, 2, 3, 4]),
                    0x3f100 | 0x22d00 | 0x22d50 => (),
                    0x3f133 => reply[2] = 4,
                    0x22d9a => reply[2..].copy_from_slice(&[0x52, 0x59]),
                    0x22d78 => {
                        reply[2..].copy_from_slice(if self.batch_fault == Some(HwError::Invalid) {
                            &[10, 245, 16, 36]
                        } else {
                            &[11, 244, 16, 36]
                        })
                    }
                    _ => panic!("unexpected read {addr:x}"),
                }
            }
            self.spi.replies.push_back(Ok(reply));
            self.spi.transfer(tx, rx)
        }
    }

    #[test]
    fn bootloader_panel_names_select_pinned_images() {
        assert_eq!(
            Firmware::select(b"foo panel_name=dsi_k10a_42_02_0b_dsc_vdo bar"),
            Firmware::Second
        );
        assert_eq!(
            Firmware::select(b"panel_name=dsi_k10a_36_02_0a_dsc_vdo"),
            Firmware::First
        );
        for bad in [
            b"".as_slice(),
            b"xpanel_name=dsi_k10a_42_02_0b_dsc_vdo",
            b"panel_name=dsi_k10a_42_02_0b_dsc_vdo_x",
        ] {
            assert_eq!(Firmware::select(bad), Firmware::DefaultFirst);
        }
        assert_ne!(Firmware::First.digest(), Firmware::Second.digest());
    }

    fn test_image() -> std::vec::Vec<u8> {
        let mut fw = vec![0; FW_SIZE];
        fw[24..32].copy_from_slice(&[1, 2, 3, 4, 5, 6, 7, 8]);
        fw[0x28] = 0x12;
        for (i, (src, addr, len)) in REGIONS.into_iter().enumerate() {
            let pos = [0, 12, 0xf0, 0x180d0, 0x180e0][i];
            let fields = if i < 2 {
                [src, addr, len - 1]
            } else {
                [addr, len - 1, src]
            };
            for (slot, value) in fw[pos..].as_chunks_mut::<4>().0.iter_mut().zip(fields) {
                slot.copy_from_slice(&value.to_le_bytes());
            }
        }
        fw
    }

    fn staging() -> FwBatch {
        FwBatch {
            pages: core::array::from_fn(|_| FwPage {
                select: [0; 3],
                change_page: false,
                tx: [0; 129],
                len: 0,
            }),
            count: 0,
        }
    }

    fn ready_bus() -> BootBus {
        BootBus {
            ready: true,
            ..BootBus::default()
        }
    }

    // Each log entry is one assertion through deassertion, including the
    // reset, CRC and read traffic that must stay outside the SRAM messages.
    fn compare_upload(image: &[u8]) -> std::vec::Vec<usize> {
        let mut single = ready_bus();
        Controller::default().start(&mut single, image).unwrap();
        let mut batched = ready_bus();
        let mut sizes = vec![];
        let mut chip = Controller::default();
        chip.start_batched(&mut batched, image, &mut staging(), |bus, batch| {
            let mut count = 0;
            for tx in batch.transfers() {
                assert_eq!(tx.as_ptr() as usize % 4, 0);
                assert!((1..=129).contains(&tx.len()));
                bus.transfer(tx, &mut [0; 129][..tx.len()])?;
                count += 1;
            }
            assert!((1..=FwBatch::TRANSFERS).contains(&count));
            sizes.push(count);
            Ok(())
        })
        .unwrap();
        assert!(batched.batch_enabled());
        assert_eq!(single.spi.log, batched.spi.log);
        assert_eq!(single.delay.elapsed_us, batched.delay.elapsed_us);
        assert_eq!(chip.page, EVENT >> 7);
        sizes
    }

    fn two_regions(first: (u32, u32), second: (u32, u32)) -> std::vec::Vec<u8> {
        let mut fw = vec![0; FW_SIZE];
        for (i, byte) in fw.iter_mut().enumerate().skip(2048) {
            *byte = (i ^ (i >> 8)) as u8;
        }
        let fields = [2048, first.0, first.1 - 1, 0, second.0, second.1 - 1];
        for (slot, value) in fw.as_chunks_mut::<4>().0.iter_mut().zip(fields) {
            *slot = value.to_le_bytes();
        }
        fw[24..28].copy_from_slice(&[1, 2, 3, 4]);
        fw
    }

    #[test]
    fn full_payload_preserves_wire_log_in_68_messages() {
        // Upload all bytes, including the header as a separate partition.
        let fw = two_regions((0, FW_SIZE as u32 - 2048), (0x30000, 2048));
        let sizes = compare_upload(&fw);
        assert_eq!(sizes, [32; 68]);
        assert_eq!(sizes.iter().sum::<usize>(), 2176);
    }

    #[test]
    fn stock_regions_and_partial_batches_match_single_writes() {
        let mut fw = test_image();
        fw[24..28].copy_from_slice(&[1, 2, 3, 4]);
        let sizes = compare_upload(&fw);
        assert_eq!(sizes.len(), 51);
        assert_eq!(sizes.iter().sum::<usize>(), 1538);
        assert_eq!(sizes.last(), Some(&4));
        // Start at the last byte of a page. The second region continues
        // on the cached page, so its 31 bytes require just one FIFO write.
        let odd = two_regions((127, 2051), (2178, 31));
        assert_eq!(compare_upload(&odd), [32, 4, 1]);
    }

    #[test]
    fn partial_batch_error_restarts_before_crc() {
        let fw = two_regions((0, 4096), (0x30000, 2048));
        let mut bus = ready_bus();
        let mut chip = Controller::default();
        let mut sent = 0;
        let result = chip.start_batched(&mut bus, &fw, &mut staging(), |bus, batch| {
            for tx in batch.transfers() {
                if sent == 39 {
                    return Err(HwError::Errno(-121));
                }
                bus.transfer(tx, &mut [0; 129][..tx.len()])?;
                sent += 1;
            }
            Ok(())
        });
        result.unwrap();
        assert_eq!(sent, 39);
        assert_eq!(bus.disabled_at, Some(4 + 39));
        assert_eq!(bus.delay.elapsed_us, 6000 + 12000 + 16000);
        let mut clean = ready_bus();
        Controller::default().start(&mut clean, &fw).unwrap();
        assert_eq!(&bus.spi.log[4 + 39 + 2..], clean.spi.log);
    }

    #[test]
    fn failed_single_retry_returns_its_error_without_another_reset() {
        let fw = two_regions((0, 4096), (0x30000, 2048));
        let mut bus = BootBus::default();
        let result = Controller::default()
            .start_batched(&mut bus, &fw, &mut staging(), |_, _| Err(HwError::Io));
        assert_eq!(result, Err(HwError::Timeout));
        assert_eq!(bus.disabled_at, Some(4));
        assert_eq!(bus.delay.elapsed_us, 6000 + 12000 + 606000);
    }

    fn check_verification_fallback(fault: HwError, first_us: u64) {
        let fw = two_regions((0, 4096), (0x30000, 2048));
        let mut bus = ready_bus();
        bus.batch_fault = Some(fault);
        let mut chip = Controller::default();
        let mut batch = staging();
        let mut submits = 0;
        chip.start_batched(&mut bus, &fw, &mut batch, |bus, batch| {
            assert!(bus.batch_enabled());
            assert_eq!(batch.transfers().count(), FwBatch::TRANSFERS);
            for tx in batch.transfers() {
                bus.transfer(tx, &mut [0; 129][..tx.len()])?;
            }
            submits += 1;
            Ok(())
        })
        .unwrap();
        assert_eq!(submits, 3);
        assert_eq!(bus.delay.elapsed_us, first_us + 12000 + 16000);
        assert_eq!(chip.page, EVENT >> 7);
        let retry = bus.disabled_at.unwrap() + 2;
        assert_eq!(bus.spi.log[retry - 1], [0x80, 0x5a]);
        let next = bus.spi.log.len();
        assert_eq!(bus.spi.log[retry], page_select(0x3f0fe));
        assert_eq!(bus.spi.log[retry + 1], [0xfe, 0x69]);
        assert_eq!(bus.writes.iter().filter(|w| w.0 == 0x3f0fe).count(), 2);

        chip.start_batched(&mut bus, &fw, &mut batch, |_, _| unreachable!())
            .unwrap();
        assert_eq!(bus.spi.log[retry..next], bus.spi.log[next..]);
    }

    #[test]
    fn complete_batches_with_bad_ilm_retry_once_and_stay_unbatched() {
        check_verification_fallback(BAD_IMAGE, 16000);
    }

    #[test]
    fn complete_batches_without_ready_retry_once_and_stay_unbatched() {
        check_verification_fallback(HwError::Timeout, 606000);
    }

    #[test]
    fn invalid_preflight_preserves_batching_and_panel() {
        let mut bus = ready_bus();
        let mut chip = Controller::default();
        let mut fw = test_image();
        fw[0x180d4..0x180d8].fill(0xff);
        let result = chip.start_batched(&mut bus, &fw, &mut staging(), |_, _| unreachable!());
        assert_eq!(result, Err(BAD_IMAGE));
        assert!(bus.batch_enabled());
        assert!(bus.spi.log.is_empty());
        assert_eq!(bus.delay.elapsed_us, 0);
    }

    #[test]
    fn boot_programs_both_crc_engines_and_gates_only_ilm() {
        let mut bus = BootBus {
            ready: true,
            ..BootBus::default()
        };
        let mut c = Controller::default();
        let mut image = test_image();
        image[24..32].copy_from_slice(&[1, 2, 3, 4, 5, 6, 7, 8]);
        c.start(&mut bus, &image).unwrap();
        assert_eq!(bus.delay.elapsed_us, 16000);
        assert_eq!(c.page, EVENT >> 7);
        assert_eq!(bus.writes[0], (0x3f0fe, vec![0x69]));
        let mut writes = bus.writes[2..].iter();
        for (src, dst, len) in REGIONS {
            let mut off = 0;
            while off < len {
                let (addr, chunk) = writes.next().unwrap();
                assert_eq!(*addr, dst + off);
                let start = (src + off) as usize;
                assert_eq!(chunk, &image[start..start + chunk.len()]);
                off += chunk.len() as u32;
            }
            assert_eq!(off, len);
        }
        assert_eq!(
            writes.as_slice(),
            &[
                (0x3f128, vec![0; 3]),
                (0x3f118, vec![0xeb, 0x24, 1]),
                (0x3f100, vec![1, 2, 3, 4]),
                (0x3f12c, vec![0x10, 0x71, 2]),
                (0x3f130, vec![0xf7, 0x44, 0]),
                (0x3f104, vec![5, 6, 7, 8]),
                (0x3f30e, vec![0x83]),
                (0x22d60, vec![0]),
                (0x22d50, vec![0xae]),
                (0x3f10d, vec![1])
            ]
        );
    }

    #[test]
    fn truncated_image_and_boot_timeout() {
        let mut bus = BootBus::default();
        let mut c = Controller::default();
        assert_eq!(c.start(&mut bus, &[0; 32]), Err(BAD_IMAGE));
        let mut bad = test_image();
        bad[0x180d4..0x180d8].fill(0xff);
        assert_eq!(c.start(&mut bus, &bad), Err(BAD_IMAGE));
        assert!(bus.spi.log.is_empty());
        assert_eq!(c.start(&mut bus, &test_image()), Err(HwError::Timeout));
        assert_eq!(bus.delay.elapsed_us, 606000);
    }

    #[test]
    fn modes() {
        for (mode, val, cmd) in [
            (2, 3, [0x71, 2]),
            (3, -1, [0x70, 0]),
            (7, 4, [0x72, 3]),
            (8, 1, [0xbc, 0]),
            (8, 3, [0xbb, 0]),
            (8, 0, [0xba, 0]),
            (11, 1, [0x75, 0]),
            (11, 0, [0x76, 0]),
        ] {
            assert_eq!(command(mode, val), Some(cmd));
        }
        assert_eq!(command(14, 1), None);
    }

    #[test]
    fn palm_switch_and_reports_are_independent() {
        let mut d = Display::default();
        let mut c = Controller::default();
        let mut bus = BootBus::default();
        assert_eq!(
            d.configure_palm(b"1", |_| Err(HwError::Timeout)),
            Err(HwError::Timeout)
        );
        assert!(!d.palm_enabled());
        assert_eq!(
            d.configure_palm(b"2", |_| unreachable!()),
            Err(HwError::Invalid)
        );
        assert_eq!(
            d.configure_palm(b"1", |on| c.set_palm(&mut bus, on)),
            Ok(false)
        );
        let mut p = [0; BYTES];
        p[..3].copy_from_slice(&[30 << 3, 4, 3]);
        assert_eq!(d.palm_event(&p), None);
        p[64] = 9;
        assert_eq!(d.palm_event(&p), Some(true));
        assert_eq!(d.palm_event(&p), Some(false));
        assert_eq!(d.read_attr(b"palm_sensor"), Ok(Reading::Number(1)));
        p[2] = 4;
        p[64] = 8;
        assert_eq!(d.palm_event(&p), Some(true));
        assert_eq!(
            d.configure_palm(b"0", |on| c.set_palm(&mut bus, on)),
            Ok(false)
        );
        assert_eq!(bus.writes, [(CMD, vec![0x73]), (CMD, vec![0x74])]);
        d.display(false);
        assert_eq!(d.configure_palm(b"1", |_| unreachable!()), Ok(false));
        assert!(d.palm_enabled());
    }

    #[test]
    fn mode_errors_reach_caller() {
        let mut c = Controller::default();
        let mut bus = MockSpi::default();
        bus.replies.push_back(Err(HwError::Errno(-121)));
        assert_eq!(c.set_mode(&mut bus, 7, 2), Err(HwError::Errno(-121)));
        assert_eq!(c.set_mode(&mut bus, 19, 1), Err(HwError::Errno(-95)));
    }
    #[test]
    fn active_on_revalidates_even_without_blank() {
        for (state, info, ok) in [
            (0xa1, 11, true),
            (0xaf, 11, true),
            (0xa0, 11, false),
            (0xb0, 11, false),
            (255, 11, false),
            (0xa1, 10, false),
        ] {
            let mut d = Display {
                on: true,
                ..Display::default()
            };
            assert_eq!(d.display(true), Transition::Reload);
            assert!(d.needs_reload() && d.can_verify(true, false));
            let mut chip = Controller {
                page: EVENT >> 7,
                ..Controller::default()
            };
            let mut bus = MockSpi::default();
            bus.replies.extend([
                Ok(vec![0; 3]),
                Ok(vec![0, 0, state]),
                Ok(vec![0, 0, info, !info, 16, 36]),
            ]);
            assert_eq!(chip.verify(&mut bus).is_ok(), ok);
            assert_eq!(bus.log[0], [255, 4, 0x5a]);
            assert_eq!(bus.log[1], [0x60, 0, 0]);
            assert!(!d.can_verify(true, true));
            d.recovery = Recovery::Watchdog;
            assert!(!d.can_verify(true, false));
            d.resumed(true);
            assert!(!d.needs_reload());
        }
        let mut bus = MockSpi::default();
        bus.replies.extend([Ok(vec![0; 3]), Err(HwError::Timeout)]);
        let mut chip = Controller::default();
        assert_eq!(chip.verify(&mut bus), Err(HwError::Timeout));
        assert_eq!(chip.page, u32::MAX);
    }

    #[test]
    fn register_and_pm_interleavings() {
        use crate::bus::{PanelState, Slot};
        let mut latest = PanelState::default();
        assert_eq!(latest.on, None);
        latest.record(false);
        latest.record(true);
        let mut slot = Slot::EMPTY;
        slot.update(1, true).unwrap();
        assert!(slot.update(2, true).is_err());
        let mut d = Display {
            on: true,
            generation: latest.generation,
            ..Display::default()
        };
        assert_eq!(d.generation, 2);
        assert_eq!(d.display(latest.on.unwrap()), Transition::Reload);
        d.pm_suspended = true;
        assert!(!d.accept_irq() && d.pending_irq && !d.needs_reload());
        assert_eq!(d.display(false), Transition::Blank);
        assert!(!d.can_blank(2) && !d.pending_irq);
        d.generation = 3;
        d.pm_suspended = false;
        assert!(!d.needs_reload() && !d.can_blank(2));
        d.pm_suspended = true;
        assert_eq!(d.display(true), Transition::Idle);
        assert!(d.verify_pending && !d.needs_reload());
        d.pm_suspended = false;
        assert!(d.needs_reload());
        d.mode = PanelMode::GestureWake;
        d.recovery = Recovery::Storm;
        d.display(false);
        assert!(!d.needs_reload());
        d.retained = true;
        assert!(d.needs_reload());
        d.recovery = Recovery::Quarantine;
        assert!(!d.accept_irq() && !d.needs_reload());
        d.stopping = true;
        assert_eq!(d.display(true), Transition::Idle);
        assert!(!d.needs_reload() && !d.accept_irq());
    }

    #[test]
    fn gesture_entry_trace() {
        use std::cell::RefCell;
        struct Trace<'a>(&'a RefCell<std::vec::Vec<u32>>, u8);
        impl SpiBus for Trace<'_> {
            fn transfer(&mut self, tx: &[u8], rx: &mut [u8]) -> HwResult {
                let event = match tx {
                    [255, 4, 90] => 1,
                    [96, 0, 0] => {
                        rx[2] = 0xa1;
                        2
                    }
                    [0xd0, 0x13] => 3,
                    [0x50, 0, 0, 0] => 5,
                    [0xd0, 0x11] => 6,
                    _ => panic!(),
                };
                self.0.borrow_mut().push(event);
                if self.1 == event as u8 {
                    Err(HwError::Io)
                } else {
                    Ok(())
                }
            }
        }
        impl Delay for Trace<'_> {
            fn delay_us(&mut self, us: u32) {
                self.0.borrow_mut().push(us);
            }
        }
        for fail in [0, 2, 3, 4, 5] {
            let log = RefCell::new(vec![]);
            let mut bus = Trace(&log, fail);
            let mut chip = Controller::default();
            let mut votes = 0;
            let result = chip.gesture(&mut bus, || {
                log.borrow_mut().push(4);
                if fail == 4 {
                    return Err(HwError::Io);
                }
                votes += 1;
                Ok(())
            });
            if fail == 0 {
                assert_eq!(result, Ok(()));
                assert_eq!(votes, 1);
                assert_eq!(
                    *log.borrow(),
                    [10000, 1, 2, 3, 4, 10000, 5, 10000, 1, 50000]
                );
            } else {
                assert!(result.is_err());
                assert_eq!(votes, u8::from(fail == 5));
                chip.sleep(&mut bus, false).unwrap();
                assert_eq!(log.borrow().last(), Some(&6));
            }
        }
    }

    #[test]
    fn classify_and_throttle() {
        let mut raw = [255; 67];
        raw[2..8].fill(0x77);
        assert_eq!(
            classify(Some(raw[2..].try_into().unwrap())),
            Report::Handshake
        );
        assert_eq!(classify(None), Report::Transport);
        for marker in [[253; 6], [254; 6], [253, 254, 254, 253, 254, 253]] {
            raw[2..8].copy_from_slice(&marker);
            assert_eq!(
                classify(Some(raw[2..].try_into().unwrap())),
                Report::Watchdog
            );
        }
        for id in [15, 30] {
            let mut tap = [0; BYTES];
            tap[..3].copy_from_slice(&[id << 3, 1, 15]);
            let mut tap = seal(tap);
            assert_eq!(classify(Some(&tap)), Report::Tap);
            tap[64] ^= 1;
            assert_eq!(classify(Some(&tap)), Report::Corrupt);
        }
        let mut active = Guard::default();
        let mut gesture = Guard::default();
        gesture.entered(0);
        for n in 0..1320 {
            let now = n * 1000 / 22;
            assert!(matches!(
                active.observe(now, false, Report::Handshake),
                Recovery::None | Recovery::Check
            ));
            assert_eq!(
                gesture.observe(now, true, Report::Handshake),
                Recovery::None
            );
        }
        let mut w = Guard::default();
        w.entered(0);
        for n in 0..11 {
            assert_eq!(w.observe(500 + n, true, Report::Watchdog), Recovery::None);
        }
        for n in 0..11 {
            assert_eq!(
                w.observe(600 + n, true, Report::Watchdog),
                if n == 10 {
                    Recovery::Watchdog
                } else {
                    Recovery::None
                }
            );
        }
        for reason in [Report::Handshake, Report::Transport, Report::Corrupt] {
            let mut g = Guard::default();
            for cycle in 0..3 {
                g.entered(cycle * 1000);
                for n in 0..32 {
                    let r = g.observe(cycle * 1000 + 600 + n * 1000 / 212, true, reason);
                    assert_eq!(
                        r,
                        if n < 31 {
                            Recovery::None
                        } else if cycle < 2 {
                            Recovery::Storm
                        } else {
                            Recovery::Quarantine
                        }
                    );
                }
            }
            assert_eq!(g.attempts, 2);
        }
        let mut frame = [0; BYTES];
        frame[0] = 9;
        frame[6] = 17;
        let contacts = classify(Some(&seal(frame)));
        assert!(matches!(contacts, Report::Contacts(_)));
        for n in 0..1000 {
            assert_eq!(gesture.observe(61000 + n, true, contacts), Recovery::None);
        }
    }

    #[test]
    fn invalid_active_storm_is_bounded_across_worker_reloads() {
        for report in [
            Report::Watchdog,
            Report::Handshake,
            Report::Corrupt,
            Report::Transport,
        ] {
            let mut d = Display {
                on: true,
                ..Display::default()
            };
            let count = if report == Report::Watchdog { 11 } else { 32 };
            for cycle in 0..3 {
                let mut reason = Recovery::None;
                for i in 0..count {
                    reason = d.guard.observe(500 * cycle + i * 1000 / 212, false, report);
                }
                d.recovery = reason;
                assert!(matches!(reason, Recovery::Storm | Recovery::Watchdog));
                assert_eq!(d.guard.allow_active_reload(cycle * 500 + 200), cycle < 2);
                if cycle < 2 {
                    assert!(d.needs_reload());
                    d.resumed(true);
                } else {
                    d.recovery = Recovery::Quarantine;
                    d.mode = PanelMode::DeepSleep;
                    assert!(!d.needs_reload() && !d.accept_irq());
                    assert_eq!(d.display(false), Transition::Idle);
                    assert_eq!(d.display(true), Transition::Reload);
                    d.resumed(true);
                    assert!(d.accept_irq());
                    assert_eq!(d.guard.active_reloads, 0);
                }
            }
        }
    }

    #[test]
    fn heartbeat_deadlines_ignore_blank_suspend_and_stronger_recovery() {
        let mut d = Display {
            on: true,
            ..Display::default()
        };
        let frame = Report::Contacts(Slots::default());
        d.guard.observe(1, false, frame);
        assert_eq!(d.check_heartbeat(2000), None);
        d.guard.observe(2100, false, Report::Handshake);
        assert_eq!(d.check_heartbeat(3600), Some(1));
        d.guard.observe(3600, false, frame);
        assert_eq!(d.check_heartbeat(3601), Some(1500));
        d.pm_suspended = true;
        assert_eq!(d.check_heartbeat(5101), None);
        assert_eq!(d.recovery, Recovery::None);
        d.pm_suspended = false;
        d.recovery = Recovery::Watchdog;
        assert_eq!(d.check_heartbeat(5200), None);
        assert_eq!(d.recovery, Recovery::Watchdog);
        d.recovery = Recovery::None;
        assert_eq!(d.check_heartbeat(5201), None);
        assert_eq!(d.recovery, Recovery::Silent);
        assert!(d.needs_reload() && !d.can_verify(true, false));
        d.resumed(true);
        assert_eq!(d.check_heartbeat(7400), None);
        assert!(!d.needs_reload());
        d.guard.observe(8000, false, Report::Handshake);
        d.display(false);
        d.guard.entered(8020);
        d.guard.observe(8100, true, Report::Handshake);
        assert_eq!(d.check_heartbeat(10000), None);
        assert_eq!(d.recovery, Recovery::None);
        assert_eq!(d.guard.heartbeat_deadline, 0);
    }

    #[test]
    fn failed_verification_and_silence_share_the_active_budget() {
        let mut d = Display {
            on: true,
            ..Display::default()
        };
        for (i, r) in [Recovery::Check, Recovery::Silent, Recovery::Storm]
            .into_iter()
            .enumerate()
        {
            d.recovery = r;
            assert_eq!(d.guard.allow_active_reload(500 + i as u64), i < 2);
            if i < 2 {
                d.resumed(true);
            }
        }
        assert!(!d.guard.allow_active_reload(10499));
        assert!(d.guard.allow_active_reload(10500));
    }

    #[test]
    fn normal_heartbeats_and_dense_valid_contacts_do_not_reset_the_panel() {
        let mut g = Guard::default();
        for i in 0..1000 {
            let t = i * 1000 / 22;
            assert_eq!(g.observe(t, false, Report::Handshake), Recovery::None);
            for j in 1..=12 {
                assert_eq!(
                    g.observe(t + j * 3, false, Report::Contacts(Slots::default())),
                    Recovery::None
                );
            }
        }
        assert_eq!(g.active_reloads, 0);
    }

    #[test]
    fn fw02_info_failure_restarts_once() {
        check_verification_fallback(HwError::Invalid, 16000);
        let mut bus = ready_bus();
        bus.batch_fault = Some(HwError::Invalid);
        let mut chip = Controller {
            firmware: Firmware::First,
            ..Controller::default()
        };
        chip.start(&mut bus, &test_image()).unwrap();
        assert_eq!(chip.pid, [0x52, 0x59]);
        assert_eq!(chip.crc_flags, if crate::TRACE_TOUCH_BOOT { 4 } else { 0 });
        assert_ne!(chip.results[4..], test_image()[28..32]);
        assert_eq!(chip.page, EVENT >> 7);
        assert_eq!(bus.spi.log.last().unwrap().len(), 67);
        assert_eq!(bus.spi.log[bus.spi.log.len() - 2], [255, 4, 90]);
    }

    #[test]
    fn spi_transfer_descriptor_oracle() {
        let counts = compare_upload(&test_image());
        assert_eq!(counts.len(), 51);
        assert_eq!(counts.iter().sum::<usize>(), 2 * 769);
        assert_eq!(REGIONS.iter().map(|r| r.2).sum::<u32>(), 97960);
    }
}
