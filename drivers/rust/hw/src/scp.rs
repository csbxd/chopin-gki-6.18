// SPDX-License-Identifier: GPL-2.0-only
//! MT6885 legacy IPI, NanoHub and Android HF wire formats.

#![forbid(unsafe_code)]

use crate::hw_traits::{HwError, HwResult, Mmio};

/// Shared FIFO header length in bytes.
pub const HEADER: u32 = 16;
/// Firmware record length in bytes.
pub const RECORD: u32 = 44;
/// Usable bytes rounded down to whole records.
pub const FIFO: u32 = ((0x100000 - HEADER) / RECORD) * RECORD;
/// NanoHub write-event reason.
pub const WRITE_EVENT: u32 = 0x1091;
/// Mask interrupt 2 for AP sleep.
pub const MASK: u32 = 0x1081;
/// Restore interrupt 2 on resume.
pub const UNMASK: u32 = 0x1082;
/// Firmware rate sentinel for on-change sensors.
pub const ON_CHANGE: u32 = 0xffffff01;
/// Screen-off batch duration and maximum latency in nanoseconds.
pub const BATCH: u64 = 2_000_000_000;
/// Per-reader ring capacity including its sentinel slot.
pub const DEPTH: usize = 512;
/// HF event size in bytes.
pub const EVENT: usize = 76;
/// HF ioctl packet size in bytes.
pub const PACKET: usize = 168;
/// HF write command size in bytes.
pub const COMMAND: usize = 52;

/// Read a little-endian word, or zero for short input.
pub fn le32(bytes: &[u8]) -> u32 {
    match bytes {
        [a, b, c, d, ..] => u32::from_le_bytes([*a, *b, *c, *d]),
        _ => 0,
    }
}

/// Read a little-endian timestamp, or zero for short input.
pub fn le64(bytes: &[u8]) -> u64 {
    match bytes {
        [a, b, c, d, e, f, g, h, ..] => u64::from_le_bytes([*a, *b, *c, *d, *e, *f, *g, *h]),
        _ => 0,
    }
}

/// Copy the common prefix without touching trailing bytes.
pub fn put(dst: &mut [u8], src: &[u8]) {
    for (d, s) in dst.iter_mut().zip(src) {
        *d = *s;
    }
}

/// Pack a zero-padded 34-word outgoing IPI.
pub fn pool_frame(id: u32, data: &[u8]) -> Option<[u8; 136]> {
    if data.len() > 128 {
        return None;
    }
    let mut frame = [0; 136];
    put(&mut frame, &id.to_le_bytes());
    put(&mut frame[4..], &(data.len() as u32).to_le_bytes());
    put(&mut frame[8..], data);
    Some(frame)
}

// Feed zero-padded LE words to a non-reflected, MSB-first CRC engine.
/// Compute the stock padded, MSB-first word CRC.
pub fn crc(bytes: &[u8]) -> u32 {
    let mut state = !0u32;
    for chunk in bytes.chunks(4) {
        let mut word = [0; 4];
        put(&mut word, chunk);
        state ^= u32::from_le_bytes(word);
        for _ in 0..32 {
            state = (state << 1) ^ if state >> 31 != 0 { 0x04c11db7 } else { 0 };
        }
    }
    state
}

/// Encode a configuration, calibration or flush command and return its length.
pub fn config(
    out: &mut [u8; 82],
    seq: u32,
    ty: u8,
    mode: u8,
    rate: u32,
    latency: u64,
    extra: &[u8],
) -> Option<usize> {
    if extra.len() > 48 || (!extra.is_empty() && mode != 3) {
        return None;
    }
    out.fill(0);
    out[0] = 0x31;
    put(&mut out[1..], &seq.to_le_bytes());
    put(&mut out[5..], &WRITE_EVENT.to_le_bytes());
    out[9] = 20 + extra.len() as u8;
    put(&mut out[10..], &0x300u32.to_le_bytes());
    if mode == 1 {
        put(&mut out[14..], &latency.to_le_bytes());
    }
    put(&mut out[22..], &rate.to_le_bytes());
    out[26] = ty;
    out[27] = mode;
    put(&mut out[30..], extra);
    let end = 30 + extra.len();
    let sum = crc(out.get(..end)?);
    put(out.get_mut(end..)?, &sum.to_le_bytes());
    Some(end + 4)
}

/// Encode a mask or unmask command for interrupt 2.
pub fn interrupt(seq: u32, reason: u32) -> [u8; 15] {
    let mut msg = [0; 15];
    msg[0] = 0x31;
    put(&mut msg[1..], &seq.to_le_bytes());
    put(&mut msg[5..], &reason.to_le_bytes());
    msg[9] = 1;
    msg[10] = 2;
    let sum = crc(&msg[..11]);
    put(&mut msg[11..], &sum.to_le_bytes());
    msg
}

#[derive(Clone, Copy, Debug, PartialEq)]
/// Validated NanoHub reply header and first status byte.
pub struct Reply {
    /// Request sequence echoed by firmware.
    pub seq: u32,
    /// NanoHub command identifier.
    pub reason: u32,
    /// Declared payload length.
    pub bytes: u8,
    /// First payload byte or zero when absent.
    pub status: u8,
}

/// Validate framing, exact length and CRC.
pub fn reply(msg: &[u8]) -> Option<Reply> {
    if msg.len() < 14 || msg[0] != 0x31 || msg.len() != 14 + usize::from(msg[9]) {
        return None;
    }
    let end = 10 + usize::from(msg[9]);
    if crc(msg.get(..end)?) != le32(msg.get(end..)?) {
        return None;
    }
    Some(Reply {
        seq: le32(&msg[1..]),
        reason: le32(&msg[5..]),
        bytes: msg[9],
        status: if msg[9] != 0 { msg[10] } else { 0 },
    })
}

/// Require aligned in-range cursors and the exact shared FIFO size.
pub fn fifo_valid(rp: u32, wp: u32, size: u32) -> bool {
    size == FIFO && rp < size && wp < size && rp.is_multiple_of(RECORD) && wp.is_multiple_of(RECORD)
}

/// Advance a validated FIFO cursor by one record.
pub fn next_record(rp: u32) -> u32 {
    if rp == FIFO - RECORD {
        0
    } else {
        rp.wrapping_add(RECORD)
    }
}

/// Validate HF direction, packet size, type and number.
pub fn ioctl(cmd: u32) -> Option<u8> {
    match cmd {
        0xc0a86101 | 0xc0a86106..=0xc0a86108 | 0x40a86102..=0x40a86105 => Some(cmd as u8),
        _ => None,
    }
}

/// Convert the requested nanosecond period to a clamped firmware rate and latency.
pub fn batch(ty: u8, period: i64, requested: i64) -> (u32, u64) {
    let latency = requested.clamp(0, BATCH as i64) as u64;
    match ty {
        17 => (0xffffff02, 0),
        8 | 18 | 19 | 22 | 25 | 27 | 89 => (ON_CHANGE, latency),
        _ => {
            let slow = ty == 5 || ty >= 77;
            let period = if period <= 0 && slow {
                100_000_000
            } else {
                period.clamp(5_000_000, 1_000_000_000)
            };
            let rate = 1_024_000_000_000u64.checked_div(period as u64).unwrap_or(0) as u32;
            (
                rate.min(if slow {
                    10240
                } else if ty == 2 {
                    102400
                } else {
                    204800
                }),
                latency,
            )
        }
    }
}

// Serialized by the device lock; keep one empty slot to distinguish full
// from empty, and discard the oldest record on overflow.
/// One serialized HF reader queue.
pub struct Ring {
    head: usize,
    tail: usize,
    events: [[u8; EVENT]; DEPTH],
}

impl Ring {
    /// Whether no event is available.
    pub fn empty(&self) -> bool {
        self.head == self.tail
    }
    /// Enqueue an event, returning true if the oldest event was dropped.
    pub fn push(&mut self, event: &[u8; EVENT]) -> bool {
        self.events[self.head & (DEPTH - 1)] = *event;
        self.head = self.head.wrapping_add(1) & (DEPTH - 1);
        let dropped = self.head == self.tail;
        if dropped {
            self.tail = self.tail.wrapping_add(1) & (DEPTH - 1);
        }
        dropped
    }
    /// Remove the oldest event if available.
    pub fn pop(&mut self) -> Option<[u8; EVENT]> {
        if self.empty() {
            return None;
        }
        let event = self.events[self.tail & (DEPTH - 1)];
        self.tail = self.tail.wrapping_add(1) & (DEPTH - 1);
        Some(event)
    }
}

/// Expected READY payload and TCM size.
pub const SCP_TCM: u32 = 0x180000;
/// LK image base.
pub const IMAGE: u32 = 0x9fa00000;
/// Expected base of the dynamic reserved-memory allocation.
pub const SHARED: u32 = 0x8f000000;
/// Size in bytes of each SCP reservation.
pub const BYTES: usize = 0x500000;
// LK v0x38 header lives at TCM + 4. Keep the opaque tail, including the
// extra word beyond the 13 fields named by the stock AP header.
const LOADER: usize = 0x2000;
const DRAM: usize = 0x200000;
const DRAM_SIZE: usize = 0x5a880;
const BANKS: usize = 2 * DRAM_SIZE.next_multiple_of(1024);
const _: () = assert!(DRAM + BANKS + DRAM_SIZE <= BYTES);
/// Fixed layout checked before the first release. Recovery never follows
/// addresses supplied by a running (or crashed) firmware.
pub const LK_INFO: [u32; 8] = [
    IMAGE,
    LOADER as u32,
    IMAGE + LOADER as u32,
    0x14d800,
    IMAGE + DRAM as u32,
    DRAM_SIZE as u32,
    IMAGE + (DRAM + BANKS) as u32,
    0x38,
];

const RSTN_CLR: usize = 0;
const RSTN_SET: usize = 4;
const WDT_IRQ: usize = 0x30;
const REBOOT: usize = 0x54;
const STATUS: usize = 0x70;

/// Stock scp_irq.c waits for both reboot GPRs, even for a single watchdog.
/// Clear only the latched sources after the grace period or bounded timeout.
pub fn ack_watchdog(
    [c0, c1]: &mut [impl Mmio; 2],
    mut wait: impl FnMut() -> bool,
    settle: impl FnOnce(),
) -> HwResult<bool> {
    let a = c0.read32(WDT_IRQ)? & 1;
    let b = c1.read32(WDT_IRQ)? & 1;
    if a | b == 0 {
        return Ok(false);
    }
    loop {
        let ready = (c0.read32(REBOOT)?, c1.read32(REBOOT)?);
        if ready == (0x34, 0x34) || !wait() {
            break;
        }
    }
    settle();
    if a != 0 {
        c0.write32(WDT_IRQ, a)?;
    }
    if b != 0 {
        c1.write32(WDT_IRQ, b)?;
    }
    Ok(true)
}

/// Both cores can access shared TCM. Park both before rewriting any memory.
/// A wedged core must not prevent the forced reset when the wait expires.
pub fn hold_reset(
    cores: &mut [impl Mmio; 2],
    watchdog: bool,
    mut wait: impl FnMut() -> bool,
    barrier: impl FnOnce(),
) -> HwResult {
    if watchdog {
        let [c0, c1] = cores;
        while c0.read32(STATUS)? & c1.read32(STATUS)? & 2 == 0 && wait() {}
    }
    for core in &mut *cores {
        core.write32(RSTN_SET, 1)?;
    }
    if watchdog {
        for core in &mut *cores {
            core.write32(REBOOT, 1)?;
        }
    }
    barrier();
    for core in cores {
        core.read32(RSTN_SET)?;
    }
    Ok(())
}

/// Like mt6885/scp_awake.c, stage only the loader and region descriptor.
/// The loader consumes the separate firmware image itself.
pub fn restore_memory(
    clk: &mut impl Mmio,
    tcm: &mut impl Mmio,
    image: &mut impl Mmio,
    region: &[u32; 14],
) -> HwResult {
    for off in [0x80, 0x84, 0x2c, 0x94] {
        if clk.read32(off)? != 0 {
            return Err(HwError::Io);
        }
    }
    for off in (0..SCP_TCM as usize).step_by(4) {
        tcm.write32(off, if off < LOADER { image.read32(off)? } else { 0 })?;
    }
    for (i, &v) in region.iter().enumerate() {
        tcm.write32(4 + 4 * i, v)?;
    }
    for off in (0..BANKS).step_by(4) {
        let v = if off < DRAM_SIZE {
            image.read32(DRAM + BANKS + off)?
        } else {
            0
        };
        image.write32(DRAM + off, v)?;
    }
    Ok(())
}

/// Drop stale AP-owned RX latches while both cores are held. TX SET is
/// peer-cleared. The separate SPM wake latch can outlive its mailbox IRQ.
pub fn reset_mailboxes(cfg: &mut impl Mmio, rx: &mut [impl Mmio; 4]) -> HwResult {
    for (reg, mask) in rx.iter_mut().zip(RX_OWNED) {
        let pins = reg.read32(0)? & mask;
        if pins != 0 {
            reg.write32(0, pins)?;
        }
    }
    clear_spm(cfg)
}

/// Publish the shared window and release core zero only. Its loader brings
/// up the other core. Read back the posted release before polling READY.
pub fn release_loader(core: &mut impl Mmio) -> HwResult {
    core.write32(0x44, SHARED)?;
    core.write32(0x48, BYTES as u32)?;
    if core.read32(0x44)? != SHARED || core.read32(0x48)? != BYTES as u32 {
        return Err(HwError::Io);
    }
    core.write32(RSTN_CLR, 1)?;
    core.read32(RSTN_CLR)?;
    Ok(())
}

/// Request the stock ATF 26 MHz resource for reset and balance every
/// successful vote, including if the loader times out. Stock proceeds on
/// firmware without this service. The board's scp_sel clock is critical.
pub fn recovery_clock<T>(smc: impl FnMut(u32, u32) -> i32, boot: impl FnOnce() -> T) -> T {
    with_resource_clock(1, smc, boot)
}

/// Run the operation even when ATF lacks the SCP resource service.
/// Release only successful votes and preserve the operation's result.
pub fn with_resource_clock<T>(
    req: u32,
    mut smc: impl FnMut(u32, u32) -> i32,
    body: impl FnOnce() -> T,
) -> T {
    const SCP_DVFS_CTRL: u32 = 0xc2000232;
    let voted = smc(SCP_DVFS_CTRL, req) == 0;
    let result = body();
    if voted {
        smc(SCP_DVFS_CTRL, 0);
    }
    result
}

/// Sensor FIFO physical address.
pub const FIFO_ADDR: u32 = SHARED + 0x4e300;
/// Logger control block address.
pub const LOGGER_ADDR: u32 = FIFO_ADDR + 0x100000;
/// Logger allocation size.
pub const LOGGER_SIZE: u32 = 0x180000;
/// Audio ultrasound buffer base.
pub const ULTRA: u32 = LOGGER_ADDR + LOGGER_SIZE + 0x19000 + 0x4600;
/// Audio debug buffer base.
pub const DEBUG: u32 = ULTRA + 0x19000;
/// Ambient light calibration window.
pub const ALS: u32 = DEBUG + 0x8000;
const _: () = assert!(ALS + 0x400 <= SHARED + BYTES as u32);

/// Raw-event subscription bit.
pub const RAW: u8 = 1 << 6;
/// Android type, gain, fallback name and vendor.
pub type Sensor = (u8, u32, &'static [u8], &'static [u8]);
/// Firmware-backed HF types in stable mask order.
pub const BOARD: [Sensor; 26] = [
    (1, 1000, b"icm40607_acc", b"mtk"),
    (2, 100, b"akm09919", b"akm"),
    (4, 1000000, b"icm40607_gyro", b"mtk"),
    (5, 1, b"BU27030", b"mtk"),
    (8, 1, b"proximity", b"mtk"),
    (27, 1, b"devori", b"mtk"),
    (82, 1, b"BU27030_BACK", b"xiaomi"),
    (89, 1, b"prox", b"ellip"),
    (3, 1000, b"orientation", b"mtk"),
    (9, 1000, b"gravity", b"mtk"),
    (10, 1000, b"linearacc", b"mtk"),
    (11, 1000000, b"rotvec", b"mtk"),
    (15, 1000000, b"grotvec", b"mtk"),
    (17, 1, b"significant", b"mtk"),
    (18, 1, b"stepdetector", b"mtk"),
    (19, 1, b"stepcounter", b"mtk"),
    (20, 1000000, b"gmrotvec", b"mtk"),
    (22, 1, b"tiltdetector", b"mtk"),
    (25, 1, b"pickup", b"mtk"),
    (77, 1, b"als_factory_str", b"xiaomi"),
    (78, 1, b"elevator_detect", b"xiaomi"),
    (80, 1, b"aod", b"xiaomi"),
    (81, 1, b"nonui", b"xiaomi"),
    (84, 1, b"light_smd", b"xiaomi"),
    (90, 1, b"cct", b"xiaomi"),
    (91, 1, b"cct_factory_str", b"xiaomi"),
];
const _: () = assert!(BOARD.len() <= 32);
/// Iterate HF types in mask order.
pub fn types() -> impl Iterator<Item = u8> {
    BOARD.iter().map(|entry| entry.0)
}
/// Find the bit position of an HF type.
pub fn index(ty: u8) -> Option<usize> {
    types().position(|v| v == ty)
}
/// Whether discovery should query the firmware identity.
pub fn physical(ty: u8) -> bool {
    matches!(ty, 1 | 2 | 4 | 5 | 8 | 82)
}
/// Whether to batch samples when the display is blanked.
pub fn continuous(ty: u8) -> bool {
    matches!(ty,1..=5|9..=11|15|20|82|90)
}

#[derive(Clone, Copy, Default)]
/// One reader's subscription to one type.
pub struct Request {
    /// Firmware rate or zero when disabled.
    pub rate: u32,
    /// Requested or applied batch latency in nanoseconds.
    pub latency: u64,
    /// Extra event action mask.
    pub want: u8,
    /// Outstanding flush completions.
    pub flush: u16,
    /// AP boottime at the first enable, unchanged on batch updates.
    pub start_time: i64,
    /// Last delivered sample timestamp.
    pub stamp: i64,
}
#[cfg(test)]
impl Default for Stream {
    fn default() -> Self {
        Self {
            name: [0; 16],
            rate: 0,
            latency: 0,
            received: 0,
            raw: false,
            cal: [0; 48],
            cal_len: 0,
        }
    }
}
/// Firmware configuration and calibration cache for one type.
pub struct Stream {
    /// NUL-terminated identity, empty for virtual sensors.
    pub name: [u8; 16],
    /// Firmware rate or zero when disabled.
    pub rate: u32,
    /// Requested or applied batch latency in nanoseconds.
    pub latency: u64,
    /// Valid data samples received.
    pub received: u64,
    /// Applied raw-event enable.
    pub raw: bool,
    /// Cached calibration payload.
    pub cal: [u8; 48],
    /// Bytes to replay after a reset.
    pub cal_len: usize,
}
#[cfg_attr(test, derive(Default))]
/// Shared sensor state, indexed by board position.
pub struct Hub {
    /// Stream state including spare mask positions.
    pub streams: [Stream; 32],
    /// Audio clients requesting type 89.
    pub elliptic: u32,
    /// Pending raw subscription changes.
    pub raw_dirty: u32,
    /// Calibration replay mask.
    pub cal_dirty: u32,
    /// Rate or latency updates awaiting acknowledgement.
    pub dirty: u32,
    /// Available physical and derived sensors.
    pub present: u32,
    /// Identity responses received.
    pub found: u32,
    /// AP suspend in progress.
    pub suspended: bool,
    /// Effective display or suspend batching state.
    pub screen_off: bool,
    /// Last acknowledged interrupt mask state.
    pub masked: bool,
    /// Mask command failed and needs reconciliation.
    pub mask_dirty: bool,
    /// Recovery delay exponent.
    pub retries: u32,
    /// FIFO and reader overflow count.
    pub dropped: u32,
    /// Rejected timestamps.
    pub bad_event: u32,
    /// Auxiliary records that have no measurement time (e.g. calibration).
    pub untimed_aux: u32,
    /// DATA records carrying the zero sentinel.
    pub zero_data: u32,
    /// Duplicate timestamps suppressed.
    pub backwards: u32,
    /// Invalid shared cursor snapshots.
    pub bad_fifo: u32,
    /// Whether the timestamp offset is usable.
    pub synced: bool,
    /// Fallback time anchors taken.
    pub anchors: u32,
    /// Counter-calibrated time anchors taken.
    pub syncs: u32,
    // MTK NanoHub moving_average_filter, per device, serialized by the HF lock.
    history: [i64; 16],
    tail: usize,
    count: usize,
    last_time: i64,
    /// Next sync deadline in monotonic nanoseconds.
    pub next_sync: i64,
    /// Nanoseconds added to firmware timestamps.
    pub offset: i64,
    /// Whether the shared producer cursor has advanced since reset.
    pub header_live: bool,
    /// Last shared producer cursor.
    pub header_wp: u32,
    /// Last notification producer cursor.
    pub packet_wp: u32,
    /// Seen notification kinds.
    pub notices: u32,
    /// Last notification size.
    pub length: u32,
    /// Records inspected.
    pub records: u32,
}

impl Hub {
    /// Invalidate firmware state and mark live subscriptions for replay.
    pub fn restart(&mut self) {
        self.present = 0;
        self.found = 0;
        self.header_live = false;
        self.synced = false;
        self.count = 0;
        self.last_time = 0;
        self.tail = 0;
        self.masked = false;
        self.mask_dirty = false;
        for (i, st) in self.streams.iter_mut().enumerate() {
            st.name.fill(0);
            if st.rate != 0 {
                self.dirty |= 1 << i;
            }
            if st.raw {
                self.raw_dirty |= 1 << i;
            }
            if st.cal_len != 0 {
                self.cal_dirty |= 1 << i;
            }
        }
    }
    /// Resolve an available type to its stream slot.
    pub fn slot(&self, ty: u8) -> Result<usize, i32> {
        index(ty)
            .filter(|&i| self.present & (1 << (i & 31)) != 0)
            .ok_or(HwError::Invalid.to_errno())
    }
    /// Use the notification counter pair, independent of the last FIFO record.
    /// A flush can have a zero stamp. Never move a calibrated clock to the
    /// arrival time of a delayed batch just because a packet lacks the pair.
    pub fn clock(&mut self, p: &[u8; 112], len: usize, newest: u64, now: i64, counter: u64) {
        if self.suspended {
            return;
        }
        let ts = le64(&p[16..]);
        let ticks = counter.wrapping_sub(le64(&p[24..]));
        if len < 32
            || !matches!(p[2], 1 | 4)
            || ts == 0
            || ts > i64::MAX as u64 / 2
            || ticks > 13_000_000
        {
            // Firmware without the extended notification can bootstrap once.
            if !self.synced && newest != 0 && newest < i64::MAX as u64 / 2 {
                self.offset = now.saturating_sub(newest as i64);
                self.synced = true;
                self.anchors = self.anchors.wrapping_add(1);
            }
            return;
        }
        let elapsed = now.saturating_sub(self.last_time);
        if self.last_time == 0 || elapsed > 10_000_000_000 || elapsed.is_negative() {
            self.tail = 0;
            self.count = 0;
        } else if elapsed < 10_000_000 {
            return;
        }
        self.last_time = now;
        let transfer = ((ticks * 161_319_385) >> 21) as i64;
        self.history[self.tail & 15] = now.saturating_sub(ts as i64).saturating_sub(transfer);
        self.tail = self.tail.wrapping_add(1) & 15;
        self.count = self.count.min(15) + 1;
        // 4.14 truncates relative to slot zero. Clamp intermediate arithmetic
        // rather than wrapping if a corrupt counter reaches the firmware FIFO.
        let base = self.history[0];
        let mut sum = 0i64;
        for &v in self.history.iter().take(self.count).skip(1) {
            sum = sum.saturating_add(v.saturating_sub(base));
        }
        self.offset = base.saturating_add(sum / self.count as i64);
        self.syncs = self.syncs.wrapping_add(1);
        self.synced = true;
    }
    /// Record the firmware-selected physical sensor name.
    pub fn identity(&mut self, p: &[u8; 112]) {
        let ty = p[0].wrapping_add(1);
        let Some(i) = index(ty) else {
            return;
        };
        let i = i & 31;
        self.found |= 1 << i;
        if !physical(ty) || p[8] == 0 {
            return;
        }
        // The firmware selects the physical part. Never gate registration
        // on a model string or copy bytes past the first NUL into userspace.
        let name = &mut self.streams[i].name;
        name.fill(0);
        for (dst, &src) in name[..15].iter_mut().zip(&p[8..23]) {
            if src == 0 {
                break;
            }
            *dst = src;
        }
        self.present |= 1 << i;
    }

    /// Derive virtual sensors from detected physical devices.
    pub fn discover(&mut self) -> HwResult {
        let present = self.present;
        if present & 1 == 0 {
            return Err(HwError::NoDev);
        }
        let mag = present & 2 != 0;
        let gyro = present & 4 != 0;
        let als = present & 8 != 0;
        for (i, ty) in types().enumerate() {
            let supported = match ty {
                3 | 11 => mag && gyro,
                9 | 10 | 15 => gyro,
                20 => mag,
                89 | 77 | 80 | 81 | 84 | 90 | 91 => als,
                17 | 18 | 19 | 22 | 25 | 27 | 78 => true,
                _ => false,
            };
            if supported {
                self.present |= 1 << i;
            }
        }
        Ok(())
    }

    /// Fall back to the notification cursor only until the shared header goes live.
    pub fn producer(
        &mut self,
        p: &[u8; 112],
        len: usize,
        rp: u32,
        mut wp: u32,
        size: u32,
    ) -> Option<u32> {
        if p[2] < 32 {
            self.notices |= 1 << p[2];
        }
        self.length = len as u32;
        self.header_wp = wp;
        self.packet_wp = if len >= 12 { le32(&p[8..]) } else { 0 };
        self.header_live |= wp != 0;
        if !self.header_live && len >= 12 && matches!(p[2], 1 | 4) {
            wp = self.packet_wp;
        }
        if !fifo_valid(rp, wp, size) {
            self.bad_fifo = self.bad_fifo.saturating_add(1);
            return None;
        }
        Some(wp)
    }
    /// Decode one shared FIFO record. The caller supplies ordered word reads.
    pub fn event(
        &mut self,
        mut read: impl FnMut(usize) -> u32,
        now: i64,
    ) -> Option<(usize, [u8; EVENT])> {
        let header = read(0);
        let ty = (header as u8).wrapping_add(1);
        let action = (header >> 8) as u8;

        let Ok(i) = self.slot(ty) else {
            return None;
        };
        if action > 6 {
            return None;
        }
        let mut event = [0; EVENT];

        let mut timestamp = now;
        event[8] = ty;
        event[10] = action;
        let stream = &mut self.streams[i & 31];
        if action != 1 {
            let stamp = u64::from(read(4)) | (u64::from(read(8)) << 32);
            timestamp = (stamp as i64).saturating_add(self.offset);
            // hf_manager_distinguish_event only uses the subscription time
            // for DATA. Calibration, bias and test results have their own
            // action flags and may arrive before the first timed sample.
            if action != 0 && stamp == 0 {
                self.untimed_aux = self.untimed_aux.saturating_add(1);
            }
            if action == 0 && stamp == 0 {
                self.zero_data = self.zero_data.saturating_add(1);
            }
            if stamp >= i64::MAX as u64 / 2
                || (action == 0 && (!self.synced || stamp == 0 || timestamp <= 0))
            {
                self.bad_event = self.bad_event.saturating_add(1);
                return None;
            }
            let vector = matches!(ty, 1..=4 | 9..=11 | 15 | 20);
            if vector && matches!(action, 0 | 3 | 4) {
                event[9] = read(40) as u8;
            }
            let (base, words) = match (action, ty) {
                (2, 1 | 2 | 4) | (3, 1 | 4) => (24, 3),
                (5, 1 | 2 | 4) => (40, 1),
                (0, 3 | 11 | 15 | 20) => (12, 4),
                (0, 9 | 10) => (12, 3),
                (3, 8) | (0, 8 | 89) => (12, 2),
                (0, 5 | 17 | 18 | 19 | 22 | 25 | 27) => (12, 1),
                _ => (12, 6),
            };
            for (j, dst) in event[12..]
                .as_chunks_mut::<4>()
                .0
                .iter_mut()
                .take(words)
                .enumerate()
            {
                put(dst, &read(base + 4 * j).to_le_bytes());
            }
            if action == 0 {
                stream.received = stream.received.wrapping_add(1);
            }
            if matches!(action, 2..=4) {
                let target = match (ty, action) {
                    (1 | 4, 2) => &mut stream.cal[..12],
                    (1 | 4, 3) => &mut stream.cal[12..24],
                    (4, 4) => &mut stream.cal[24..48],
                    (2, 2) => &mut stream.cal[..12],
                    (_, 3) => &mut stream.cal[..24],
                    _ => &mut stream.cal[..0],
                };
                if !target.is_empty() {
                    put(target, &event[12..]);
                    stream.cal_len = cal_size(ty);
                }
            }
        }
        put(&mut event, &timestamp.to_le_bytes());
        Some((i, event))
    }
    /// Filter one event against a subscription and update its reader queue.
    pub fn enqueue(&mut self, r: &mut Request, ring: &mut Ring, event: &[u8; EVENT]) -> bool {
        let action = event[10];
        if action > 6 {
            return false;
        }
        let timestamp = le64(event) as i64;
        if action == 1 {
            if r.flush == 0 {
                return false;
            }
            r.flush -= 1;
        } else if action == 0 {
            if r.rate == 0 || timestamp <= r.start_time {
                return false;
            }
            if timestamp == r.stamp {
                self.backwards = self.backwards.saturating_add(1);
                return false;
            }
            r.stamp = timestamp;
        } else if r.want & (1 << action) == 0 {
            return false;
        }
        if ring.push(event) {
            self.dropped = self.dropped.saturating_add(1);
        }
        true
    }
    /// Merge active reader rates, latency bounds and audio demand.
    pub fn demand(&self, ty: u8, requests: impl Iterator<Item = Request>) -> (u32, u64) {
        let mut rate = 0;
        let mut latency = u64::MAX;
        for r in requests {
            if r.rate != 0 {
                rate = rate.max(r.rate);
                latency = latency.min(r.latency);
            }
        }
        if ty == 89 && self.elliptic != 0 {
            rate = rate.max(ON_CHANGE);
            latency = 0;
        }
        if rate == 0 {
            latency = 0;
        } else if self.screen_off && continuous(ty) {
            latency = BATCH;
        }
        (rate, latency)
    }
    /// Combine AP suspend and panel blanking independently.
    pub fn power(&mut self, suspended: bool, panel_off: bool) {
        self.suspended = suspended;
        self.screen_off = suspended || panel_off;
    }
    /// Commit only acknowledged mask transitions.
    pub fn mask_result(&mut self, mask: bool, success: bool) {
        self.mask_dirty = !success;
        if success {
            self.masked = mask;
        }
    }
    /// Retry uncertain mask state only when awake.
    pub fn needs_unmask(&self) -> bool {
        !self.suspended && (self.masked || self.mask_dirty)
    }
    /// Consume one bounded recovery attempt and return milliseconds.
    pub fn retry_delay(&mut self) -> Option<u32> {
        if self.suspended || self.retries >= 3 {
            return None;
        }
        let ms = 1000 << self.retries;
        self.retries += 1;
        Some(ms)
    }
}
/// Whether a sample requires a short wake lock.
pub fn wakeup_event(event: &[u8; EVENT]) -> bool {
    event[10] == 0 && matches!(event[8], 8 | 89 | 17 | 22)
}

/// Calibration size in bytes for a sensor type.
pub fn cal_size(ty: u8) -> usize {
    match ty {
        1 | 5 | 82 | 90 | 91 => 24,
        4 => 48,
        2 => 36,
        8 => 8,
        _ => 0,
    }
}

/// Incoming pool pin mask for mailboxes 2 and 4.
pub const POOL_IN: u32 = 1 << 17;
/// Logger handshake magic.
pub const LOGGER_INIT: u32 = 0x4c4f4701;
/// Logger transmit mask.
pub const LOGGER_TX: u32 = 1 << 3;
/// Pins owned by this driver during firmware recovery.
pub const RX_OWNED: [u32; 4] = [
    (1 << 20) | (1 << 22) | (1 << 23) | SLEEP_ACK,
    POOL_IN,
    (1 << 15) | (1 << 12),
    POOL_IN,
];
/// Write-one-to-clear wake register in the CFG window.
pub const SCP_TO_SPM_REG: usize = 0x94;

/// Acknowledge the SCP wake latch.
pub fn clear_spm(cfg: &mut impl Mmio) -> HwResult {
    cfg.write32(SCP_TO_SPM_REG, 1)
}
/// Whether any mailbox has unconsumed payload.
pub fn pending([a, b, c, d]: [u32; 4]) -> bool {
    a | b | c | d != 0
}
/// Sample every mailbox before deciding whether a wakeup can be cleared.
pub fn suspend_noirq(cfg: &mut impl Mmio, rx: &mut [impl Mmio; 4]) -> HwResult {
    let mut status = [0; 4];
    for (word, reg) in status.iter_mut().zip(rx) {
        *word = reg.read32(0)?;
    }
    if pending(status) {
        return Err(HwError::Busy);
    }
    clear_spm(cfg)
}

/// Translate primary display DPMS modes to batching state.
pub fn panel_off(display: i32, mode: i32) -> Option<bool> {
    match (display, mode) {
        (0, 0) => Some(false),
        (0, 1..=5) => Some(true),
        _ => None,
    }
}

/// Validate word alignment and mailbox bounds before deriving offset and mask.
pub fn tx_slot(pin: u32, len: usize) -> HwResult<(usize, u32)> {
    if pin >= 32 || !len.is_multiple_of(4) || len > 256 - pin as usize * 8 {
        return Err(HwError::Invalid);
    }
    Ok((pin as usize * 8, 1 << pin))
}

/// Return the pin for an exact audio response layout.
pub fn audio_rx(id: u32, words: usize) -> Option<u32> {
    match (id, words) {
        (27, 2) => Some(1 << 22),
        (28, 5) => Some(1 << 23),
        _ => None,
    }
}
/// Validate the two supported audio transmit layouts.
pub fn audio_tx(id: u32, len: usize) -> bool {
    matches!((id, len), (26, 36) | (4, 40))
}

/// Advertise the fixed logger region without trusting firmware pointers.
pub fn logger_frame() -> [u8; 24] {
    let mut msg = [0; 24];
    put(&mut msg, &LOGGER_INIT.to_le_bytes());
    put(&mut msg[4..], &LOGGER_ADDR.to_le_bytes());
    put(&mut msg[8..], &LOGGER_SIZE.to_le_bytes());
    msg
}

/// Encode a sensor request, including clocks only for time sync.
pub fn query(sensor: u8, action: u8, param: u32, time: u64, ticks: u64) -> [u8; 48] {
    let mut req = [0; 48];
    req[0] = sensor;
    req[1] = action;
    put(&mut req[4..], &param.to_le_bytes());
    if action == 8 {
        put(&mut req[16..], &time.to_le_bytes());
        put(&mut req[24..], &ticks.to_le_bytes());
    }
    req
}

/// Acknowledge even malformed envelopes, but never read outside the RX half.
pub fn receive_pool(
    base: &mut impl Mmio,
    rx: &mut impl Mmio,
    bytes: &mut [u8; 112],
) -> HwResult<Option<(u32, usize)>> {
    let id = base.read32(136)?;
    let len = base.read32(140)? as usize;
    let valid = (1..=112).contains(&len) && id <= 5;
    if valid {
        for (i, dst) in bytes
            .as_chunks_mut::<4>()
            .0
            .iter_mut()
            .take(len.div_ceil(4))
            .enumerate()
        {
            put(dst, &base.read32(144 + 4 * i)?.to_le_bytes());
        }
    }
    rx.write32(0, POOL_IN)?;
    Ok(valid.then_some((id, len)))
}

/// Consume only READY and logger pins, preserving pending audio.
pub fn receive_boot(
    base: &mut impl Mmio,
    rx: &mut impl Mmio,
    second: bool,
    status: u32,
) -> HwResult<(Option<u32>, bool)> {
    let pin = if second { 15 } else { 20 };
    let mut size = None;
    let mut logger = false;
    if status & (1 << pin) != 0 {
        size = Some(base.read32(pin * 8)?);
        rx.write32(0, 1 << pin)?;
    }
    if second && status & (1 << 12) != 0 {
        logger = base.read32(12 * 8)? == LOGGER_INIT;
        rx.write32(0, 1 << 12)?;
    }
    Ok((size, logger))
}

/// MT6893 ULPOSC2 OPP, CON0 and CON1. CON2 is always 0x43.
pub const ULPOSC: [(u32, u32, u32); 3] = [
    (196, 0x005a_eb40, 0x0300_2900),
    (280, 0x003c_eb40, 0x0000_2900),
    (360, 0x0052_eb40, 0x0000_2900),
];

/// Convert the low 16 ABIST bits using the 26 MHz reference and /4 prescaler.
pub fn abist_khz(raw: u32) -> u32 {
    (u64::from(raw & 0xffff).saturating_mul(26000) >> 10).saturating_mul(4) as u32
}

/// Search the monotone trim range, then verify the selected endpoint afresh.
pub fn calibrate(mhz: u32, mut measure: impl FnMut(u8) -> HwResult<u32>) -> HwResult<u8> {
    let target = mhz.saturating_mul(1000);
    let (mut lo, mut hi) = (0u8, 127u8);
    while hi.saturating_sub(lo) > 1 {
        let mid = lo.saturating_add(hi) >> 1;
        if measure(mid)? > target {
            hi = mid;
        } else {
            lo = mid;
        }
    }
    let trim = if measure(lo)?.abs_diff(target) < measure(hi)?.abs_diff(target) {
        lo
    } else {
        hi
    };
    let actual = u64::from(measure(trim)?);
    let target = u64::from(target);
    let valid = target.saturating_mul(95) / 100..=target.saturating_mul(105) / 100;
    if trim == 0 || actual == 0 || !valid.contains(&actual) {
        return Err(HwError::Range);
    }
    Ok(trim)
}

/// Mailbox one sleep command acknowledgement.
pub const SLEEP_ACK: u32 = 1 << 26;

/// SLP_DBG_CMD_ULPOSC_CALI_VAL and packed MHz/trim argument.
pub fn sleep_frame(mhz: u32, trim: u8) -> [u8; 8] {
    let mut frame = [0; 8];
    frame[..4].copy_from_slice(&7u32.to_le_bytes());
    frame[4..].copy_from_slice(&((u32::from(trim) << 16) | mhz).to_le_bytes());
    frame
}

/// Only the two runtime oscillator OPPs may vote for an SPM voltage.
pub fn voltage_level(mhz: u32) -> Option<u32> {
    match mhz {
        196 => Some(0x0010),
        280 => Some(0x0204),
        _ => None,
    }
}

/// Firmware invalidates CURRENT_FREQ after loading the 196 MHz trim.
pub const CLK_UNINIT: u32 = 0xffff;

/// Next AP action for a single observation of the DVFS registers.
#[derive(Debug, PartialEq, Eq)]
pub enum DvfsStep {
    /// Frequency, AP request and voltage agree, with no pending IPI.
    Settled,
    /// Wait for pin 1 to drain before touching the request or voltage.
    Wait,
    /// The boot clock already matches, but the AP has not published a request.
    InitExpected,
    /// Vote before DFS on a raise or an uninitialized clock.
    Switch {
        /// Voltage level to request before switching clocks, or `None` when lowering the frequency.
        before: Option<u32>,
    },
    /// Finish DVS only after observing DFS completion and an idle pin.
    SetVoltage(u32),
}

/// Re-evaluate after each write or wait, including retries after a timeout.
/// Only zero denotes an unpublished boot request. An opposite request can
/// still take effect, so Again requires reset without changing voltage.
pub fn dvfs_step(
    target: u32,
    current: u32,
    expected: u32,
    voltage: u32,
    tx_busy: bool,
) -> HwResult<DvfsStep> {
    let level = voltage_level(target).ok_or(HwError::Invalid)?;
    if current == target && expected != 0 && expected != target {
        return Err(HwError::Again);
    }
    Ok(if tx_busy {
        DvfsStep::Wait
    } else if current != target {
        DvfsStep::Switch {
            before: (current == CLK_UNINIT || target > current).then_some(level),
        }
    } else if expected == 0 {
        DvfsStep::InitExpected
    } else if voltage != level {
        DvfsStep::SetVoltage(level)
    } else {
        DvfsStep::Settled
    })
}

impl Hub {
    /// Frequency required by acknowledged streams.
    pub fn target_freq(&self) -> u32 {
        self.freq_with(None)
    }

    /// Predict load without exposing an unacknowledged change to event dispatch.
    pub fn freq_with(&self, change: Option<(usize, u32, u64)>) -> u32 {
        if self.suspended || self.screen_off {
            return 196;
        }
        let mut active = false;
        for (i, (ty, st)) in types().zip(&self.streams).enumerate() {
            let (rate, latency) = match change {
                Some((slot, r, l)) if slot == i => (r, l),
                _ => (st.rate, st.latency),
            };
            if rate == 0 || !continuous(ty) {
                continue;
            }
            if active || matches!(ty, 3 | 9 | 10 | 11 | 15 | 20) || (rate >= 51200 && latency == 0)
            {
                return 280;
            }
            active = true;
        }
        196
    }

    /// Android drops disabled clients even if firmware misses the command.
    /// Preserve flush counters that may have changed during synchronous dispatch.
    pub fn failed_request(&mut self, i: usize, request: &mut Request, old: Request, enable: bool) {
        self.dirty |= 1 << (i & 31);
        if enable {
            request.start_time = old.start_time;
            request.rate = old.rate;
            request.latency = old.latency;
        } else {
            request.rate = 0;
            request.latency = 0;
            request.start_time = 0;
            request.stamp = 0;
        }
    }
}

/// NanoHub reply disposition after matching the sequence.
#[derive(Debug, PartialEq, Eq)]
pub enum Disposition {
    /// Transport acknowledgement, payload follows.
    Wait,
    /// Firmware asks for backoff.
    Busy,
    /// Positive command response.
    Done,
    /// NACK or invalid payload.
    Reject,
}

impl Reply {
    /// Distinguish intermediate transport replies from command completion.
    pub fn disposition(&self, reason: u32) -> Disposition {
        match self.reason {
            0 => Disposition::Wait,
            2 => Disposition::Busy,
            1 => Disposition::Reject,
            _ if self.accepted(reason) => Disposition::Done,
            _ => Disposition::Reject,
        }
    }

    /// Match the reason and command-specific acknowledgement convention.
    pub fn accepted(&self, reason: u32) -> bool {
        self.reason == reason
            && if reason == WRITE_EVENT {
                self.bytes != 0 && self.status != 0
            } else {
                self.bytes == 1 && self.status == 1
            }
    }
}

/// Commit a validated mailbox payload before ringing the pin's doorbell.
/// The caller serializes senders and waits for the previous owner to release it.
pub fn transmit(
    base: &mut impl Mmio,
    tx: &mut impl Mmio,
    pin: u32,
    data: &[u8],
    barrier: impl FnOnce(),
) -> HwResult {
    let (offset, mask) = tx_slot(pin, data.len())?;
    for (addr, word) in (offset..256).step_by(4).zip(data.as_chunks::<4>().0) {
        base.write32(addr, u32::from_le_bytes(*word))?;
    }
    barrier();
    tx.write32(0, mask)
}

/// Preserve unrelated audio pins and clear SPM only after copying the payload.
pub fn receive_audio(
    base: &mut impl Mmio,
    rx: &mut impl Mmio,
    cfg: &mut impl Mmio,
    id: u32,
    out: &mut [u32],
) -> HwResult {
    let mask = audio_rx(id, out.len()).ok_or(HwError::Invalid)?;
    if rx.read32(0)? & mask == 0 {
        return Err(HwError::Again);
    }
    let offset = mask.trailing_zeros() as usize * 8;
    for (i, word) in out.iter_mut().enumerate() {
        *word = base.read32(offset + 4 * i)?;
    }
    rx.write32(0, mask)?;
    clear_spm(cfg)
}

/// Release the AP wake request after a successful write, including on timeout.
/// The observed state is significant even if the final clear fails.
pub fn request_awake(
    infra: &mut impl crate::hw_traits::Regmap,
    awake: &mut bool,
    enable: bool,
    mut wait: impl FnMut() -> bool,
) -> HwResult {
    let bit = if enable { 1 } else { 2 };
    let req = 0xa0 | bit;
    infra.write(0xb14, req)?;
    let result = loop {
        match infra.read(0xb14) {
            Err(e) => break Err(e),
            Ok(v) if v & (0xf0 | bit) == 0xa0 => {
                *awake = enable;
                break Ok(());
            }
            Ok(_) if !wait() => break Err(HwError::Timeout),
            Ok(_) => {}
        }
    };
    result.and(infra.write(0xb18, req))
}

const EINVAL: i32 = -22;
impl Hub {
    /// Process a validated HF ioctl on one reader's subscriptions and the
    /// device's calibration window. No user pointers cross this boundary.
    pub fn ioctl(
        &self,
        nr: u8,
        pkt: &mut [u8; PACKET],
        requests: &mut [Request; 32],
        ready: bool,
        als: &mut impl Mmio,
        barrier: impl FnOnce(),
    ) -> Result<(), i32> {
        let ty = pkt[0];
        let pos = self.slot(ty);
        match nr {
            1 => pkt[4] = pos.is_ok() as u8,
            8 => pkt[4] = ready as u8,
            2..=5 => {
                let want = &mut requests[pos? & 31].want;
                if pkt[4] != 0 {
                    *want |= 1 << nr;
                } else {
                    *want &= !(1 << nr);
                }
            }
            6 => {
                let i = pos?;
                let &(_, gain, name, vendor) = BOARD.get(i).ok_or(EINVAL)?;
                let firmware = &self.streams[i & 31].name;
                pkt[4..44].fill(0);
                pkt[4] = ty;
                put(&mut pkt[8..], &gain.to_le_bytes());
                put(
                    &mut pkt[12..28],
                    if firmware[0] != 0 { firmware } else { name },
                );
                put(&mut pkt[28..44], vendor);
            }
            7 => self.custom(pos?, ty, pkt, als, barrier)?,
            _ => return Err(-25),
        }

        Ok(())
    }
    // Stock custom_cmd contains 24 float slots, then action, command,
    // tx_len, rx_len, padding and 15 words. Keep floats as opaque bytes.
    fn custom(
        &self,
        i: usize,
        ty: u8,
        p: &mut [u8; PACKET],
        als: &mut impl Mmio,
        barrier: impl FnOnce(),
    ) -> Result<(), i32> {
        if p[105] > 60 || p[106] > 60 {
            return Err(EINVAL);
        }
        let action = le32(&p[100..]);
        let kind = le32(&p[108..]);
        if ty == 5 && (1..=7).contains(&kind) {
            let slot = 4 + 48 * (kind as usize - 1);
            match action {
                0 => {
                    for (j, word) in p[108..148].as_chunks_mut::<4>().0.iter_mut().enumerate() {
                        put(
                            word,
                            &als.read32(slot.checked_add(j * 4).ok_or(EINVAL)?)
                                .map_err(|e| e.to_errno())?
                                .to_le_bytes(),
                        );
                    }
                    p[106] = 40;
                }
                1 => {
                    for (j, word) in p[108..156].as_chunks::<4>().0.iter().enumerate() {
                        als.write32(slot.checked_add(j * 4).ok_or(EINVAL)?, le32(word))
                            .map_err(|e| e.to_errno())?;
                    }
                    barrier();
                }
                _ => return Err(EINVAL),
            }
            return Ok(());
        }
        let size = cal_size(ty);
        if action != 0 || size == 0 {
            return Err(EINVAL);
        }
        let st = &self.streams[i & 31];
        p[106] = size as u8;
        put(&mut p[108..], st.cal.get(..size).ok_or(EINVAL)?);
        Ok(())
    }
}

/// Validated IPI dispatch. A bad CHRE checksum still requires a receipt.
#[derive(Debug, PartialEq)]
pub enum Packet {
    /// Elliptic audio data for the core-zero notifier.
    Audio,
    /// Sensor hub restart or first initialization.
    Init,
    /// FIFO notification with an optional producer cursor.
    Notice(Option<u32>),
    /// Sensor reply, including configuration and identity acknowledgements.
    Response,
    /// CHRE consumed-length receipt, optionally carrying a valid reply.
    Chre(Option<Reply>),
    /// No consumer for this payload.
    Ignore,
}

/// Drain one bounded burst, rechecking the pin after each receipt. Return
/// true at a reply boundary so the caller can inspect its single reply slot.
pub fn drain_pool(
    initial: u32,
    mut status: impl FnMut() -> u32,
    mut receive: impl FnMut() -> Packet,
) -> bool {
    for i in 0..16 {
        let pins = if i == 0 { initial } else { status() };
        if pins & POOL_IN == 0 {
            break;
        }
        if matches!(receive(), Packet::Chre(_) | Packet::Response) {
            return true;
        }
    }
    false
}

/// Classify only the bytes covered by the mailbox envelope.
pub fn classify(id: u32, core0: bool, ready: bool, data: &[u8]) -> Packet {
    match (id, data) {
        (4, _) if core0 && (8..=40).contains(&data.len()) => Packet::Audio,
        (3, [_, 6, 0, _, ..]) => Packet::Init,
        (3, [_, 6, kind, _, ..]) => Packet::Notice(if matches!(kind, 1 | 4) && data.len() >= 12 {
            Some(le32(&data[8..]))
        } else {
            None
        }),
        (3, [_, _, _, _, ..]) => Packet::Response,
        (1, [0x31, ..]) if ready && data.len() >= 14 => Packet::Chre(reply(data)),
        _ => Packet::Ignore,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn empty_ring() -> Ring {
        Ring {
            head: 0,
            tail: 0,
            events: [[0; EVENT]; DEPTH],
        }
    }

    #[test]
    fn pool_drain_stops_at_first_reply() {
        let first = reply(&interrupt(7, MASK));
        let second = reply(&interrupt(8, UNMASK));
        let mut burst = [
            Packet::Notice(None),
            Packet::Notice(Some(44)),
            Packet::Chre(first),
            Packet::Chre(second),
        ]
        .into_iter();
        assert!(drain_pool(POOL_IN, || POOL_IN, || burst.next().unwrap()));
        assert_eq!(burst.next(), Some(Packet::Chre(second)));
        for packet in [Packet::Chre(None), Packet::Response] {
            let mut single = Some(packet);
            assert!(drain_pool(POOL_IN, || POOL_IN, || single.take().unwrap()));
        }
    }

    #[test]
    fn pool_drain_checks_pin_and_bounds_stuck_input() {
        let mut count = 0;
        let mut consume = || {
            count += 1;
            Packet::Notice(None)
        };
        assert!(!drain_pool(0, || unreachable!(), &mut consume));
        assert!(!drain_pool(POOL_IN, || 1, &mut consume));
        assert!(!drain_pool(POOL_IN, || POOL_IN, consume));
        assert_eq!(count, 17);
    }

    #[test]
    fn crc_and_stock_config() {
        assert_eq!(crc(&[]), 0xffff_ffff);
        assert_eq!(crc(b"123456789"), 0xaff1_9057);
        let mut frame = [0xff; 82];
        assert_eq!(config(&mut frame, 1, 1, 1, 102400, 0, &[]), Some(34));
        assert_eq!(le32(&frame[30..]), 0x31ea_7032);
        assert_eq!(
            reply(&frame[..34]),
            Some(Reply {
                seq: 1,
                reason: WRITE_EVENT,
                bytes: 20,
                status: 0
            })
        );
    }

    #[test]
    fn reject_corrupt_chre() {
        let mut msg = interrupt(7, MASK);
        assert_eq!(le32(&msg[11..]), 0xd4da_cd79);
        assert_eq!(reply(&msg).unwrap().status, 2);
        for n in 0..msg.len() {
            assert_eq!(reply(&msg[..n]), None);
            msg[n] ^= 1;
            assert_eq!(reply(&msg), None);
            msg[n] ^= 1;
        }
        assert_eq!(reply(&interrupt(8, UNMASK)).unwrap().reason, UNMASK);
    }

    #[test]
    fn calibration_and_flush_layout() {
        let mut msg = [0; 82];
        assert_eq!(
            config(&mut msg, u32::MAX, 4, 3, 0, 0, &[0xaa; 48]),
            Some(82)
        );
        assert_eq!(&msg[30..78], &[0xaa; 48]);
        assert_eq!(reply(&msg).unwrap().bytes, 68);
        assert_eq!(config(&mut msg, 1, 4, 3, 0, 0, &[0; 49]), None);
        assert_eq!(config(&mut msg, 2, 4, 2, 0, 0, &[1]), None);
        assert_eq!(config(&mut msg, 3, 4, 2, 0, BATCH, &[]), Some(34));
        assert_eq!(msg[27], 2);
        assert_eq!(le64(&msg[14..]), 0);
        assert_eq!(config(&mut msg, 4, 89, 1, ON_CHANGE, BATCH, &[]), Some(34));
        assert_eq!(le64(&msg[14..]), BATCH);
        assert_eq!(le32(&msg[22..]), ON_CHANGE);
    }

    #[test]
    fn pool_envelope_and_padding() {
        for len in 0..=128 {
            let frame = pool_frame(4, &[0x55; 128][..len]).unwrap();
            assert_eq!(le32(&frame), 4);
            assert_eq!(le32(&frame[4..]), len as u32);
            assert!(frame[8..8 + len].iter().all(|&x| x == 0x55));
            assert!(frame[8 + len..].iter().all(|&x| x == 0));
        }
        assert!(pool_frame(3, &[0; 129]).is_none());
    }

    #[test]
    fn shared_fifo_geometry() {
        assert!(fifo_valid(FIFO - RECORD, 0, FIFO));
        assert_eq!(next_record(FIFO - RECORD), 0);
        assert_eq!(next_record(0), 44);
        assert!(!fifo_valid(0, FIFO, FIFO));
        assert!(!fifo_valid(FIFO, 0, FIFO));
        assert!(!fifo_valid(0, 1, FIFO));
        assert!(!fifo_valid(4, 0, FIFO));
        assert!(!fifo_valid(0, 0, FIFO + RECORD));
    }

    #[test]
    fn hf_ring_wrap_and_overflow() {
        let mut ring = empty_ring();
        let mut event = [0; EVENT];
        assert!(ring.empty());
        for i in 0..(DEPTH * 3) {
            put(&mut event, &(i as u32).to_le_bytes());
            assert_eq!(ring.push(&event), i >= DEPTH - 1);
        }
        for i in (DEPTH * 2 + 1)..(DEPTH * 3) {
            assert_eq!(le32(&ring.pop().unwrap()), i as u32);
        }
        assert_eq!(ring.pop(), None);
        assert!(!ring.push(&event));
        assert_eq!(ring.pop(), Some(event));
    }

    #[test]
    fn ioctl_direction_type_size_and_number() {
        assert_eq!((COMMAND, PACKET, EVENT), (52, 168, 76));
        for nr in 1..=8 {
            let cmd = if (2..=5).contains(&nr) {
                0x40a86100 | nr
            } else {
                0xc0a86100 | nr
            };
            assert_eq!(ioctl(cmd), Some(nr as u8));
            for bit in [8, 16, 30, 31] {
                assert_eq!(ioctl(cmd ^ (1 << bit)), None);
            }
        }
        assert_eq!(ioctl(0xc0a86100), None);
        assert_eq!(ioctl(0xc0a86109), None);
    }

    #[test]
    fn hf_rate_limits() {
        assert_eq!(batch(1, 80_000_000, i64::MAX), (12800, BATCH));
        assert_eq!(batch(1, i64::MIN, -1), (204800, 0));
        assert_eq!(batch(2, 1, 0), (102400, 0));
        assert_eq!(batch(5, -1, 0), (10240, 0));
        assert_eq!(batch(17, 1, 100), (0xffffff02, 0));
        assert_eq!(batch(89, 0, 100), (ON_CHANGE, 100));
    }

    use crate::mock::{
        Access::{Read, Write},
        MockMmio, MockRegmap,
    };

    // Real RX latches implement write-one-to-clear, unlike a register map.
    #[derive(Default)]
    struct Latch(u32);
    impl Mmio for Latch {
        fn read32(&mut self, off: usize) -> HwResult<u32> {
            assert_eq!(off, 0);
            Ok(self.0)
        }
        fn write32(&mut self, off: usize, val: u32) -> HwResult {
            assert_eq!(off, 0);
            self.0 &= !val;
            Ok(())
        }
    }

    struct Memory(std::vec::Vec<u32>);
    impl Mmio for Memory {
        fn read32(&mut self, off: usize) -> HwResult<u32> {
            assert_eq!(off % 4, 0);
            Ok(self.0[off / 4])
        }
        fn write32(&mut self, off: usize, val: u32) -> HwResult {
            assert_eq!(off % 4, 0);
            self.0[off / 4] = val;
            Ok(())
        }
    }

    #[test]
    fn watchdog_both_cores_restore_loader_and_accept_fresh_ready() {
        let mut cores: [MockMmio; 2] = Default::default();
        cores[0].regs.extend([(0x30, 1), (0x54, 0x34), (0x70, 2)]);
        cores[1].script(0x54, [Ok(0), Ok(0x34)]);
        cores[1].script(0x70, [Ok(1), Ok(3)]);
        let mut polls = 0;
        let mut settled = false;
        assert!(ack_watchdog(
            &mut cores,
            || {
                polls += 1;
                polls < 3
            },
            || settled = true
        )
        .unwrap());
        assert!(settled);
        assert_eq!(polls, 1);
        assert_eq!(cores[0].log.last(), Some(&Write(0x30, 1)));
        assert!(!cores[1].log.contains(&Write(0x30, 1)));
        let mut barrier = false;
        hold_reset(
            &mut cores,
            true,
            || {
                polls += 1;
                polls < 4
            },
            || barrier = true,
        )
        .unwrap();
        assert!(barrier);
        assert_eq!(polls, 2);
        for core in &cores {
            assert!(core
                .log
                .ends_with(&[Write(4, 1), Write(0x54, 1), Read(4, Ok(1))]));
        }

        assert_eq!(
            LK_INFO,
            [0x9fa00000, 0x2000, 0x9fa02000, 0x14d800, 0x9fc00000, 0x5a880, 0x9fcb5800, 0x38]
        );
        let mut region = [0x12345678; 14];
        region[..8].copy_from_slice(&LK_INFO);
        let mut tcm = Memory(std::vec![!0; 0x180000 / 4]);
        let mut image = Memory((1..=BYTES as u32 / 4).collect());
        let pristine = image.0.clone();
        restore_memory(&mut MockMmio::default(), &mut tcm, &mut image, &region).unwrap();
        assert_eq!(tcm.0[0], pristine[0]);
        assert_eq!(tcm.0[1..15], region);
        assert_eq!(tcm.0[15..0x800], pristine[15..0x800]);
        assert!(tcm.0[0x800..].iter().all(|&v| v == 0));
        assert_eq!(image.0[..DRAM / 4], pristine[..DRAM / 4]);
        let start = DRAM / 4;
        let backup = 0x2b5800 / 4;
        let words = 0x5a880 / 4;
        assert_eq!(
            image.0[start..start + words],
            pristine[backup..backup + words]
        );
        assert!(image.0[start + words..backup].iter().all(|&v| v == 0));
        assert_eq!(image.0[backup..], pristine[backup..]);

        let mut cfg = MockMmio::default();
        let mut rx = RX_OWNED.map(|pins| Latch(pins | 1 << 31));
        reset_mailboxes(&mut cfg, &mut rx).unwrap();
        assert!(rx.iter().all(|reg| reg.0 == 1 << 31));
        assert_eq!(cfg.log, [Write(0x94, 1)]);
        release_loader(&mut cores[0]).unwrap();
        assert!(cores[0].log.ends_with(&[
            Write(0x44, SHARED),
            Write(0x48, BYTES as u32),
            Read(0x44, Ok(SHARED)),
            Read(0x48, Ok(BYTES as u32)),
            Write(0, 1),
            Read(0, Ok(1))
        ]));
        assert!(!cores[1].log.contains(&Write(0, 1)));

        let mut base = MockMmio::default();
        base.regs.insert(160, SCP_TCM);
        let [ready, pool, ..] = &mut rx;
        let status = ready.0;
        assert_eq!(
            receive_boot(&mut base, ready, false, status),
            Ok((None, false))
        );
        ready.0 |= 1 << 20;
        let status = ready.0;
        assert_eq!(
            receive_boot(&mut base, ready, false, status),
            Ok((Some(SCP_TCM), false))
        );
        base.regs.extend([(136, 3), (140, 4), (144, 0x600)]);
        pool.0 |= 0x20000;
        let mut bytes = [0; 112];
        let (id, len) = receive_pool(&mut base, pool, &mut bytes).unwrap().unwrap();
        assert!(matches!(
            classify(id, true, true, &bytes[..len]),
            Packet::Init
        ));
        assert_eq!((ready.0, pool.0), (1 << 31, 1 << 31));
    }

    #[test]
    fn stalled_watchdog_forces_reset_and_timeout_retry_skips_reboot_gprs() {
        for fired in 0..4 {
            let mut cores: [MockMmio; 2] = Default::default();
            for (i, core) in cores.iter_mut().enumerate() {
                core.regs.insert(0x30, (fired >> i) & 1);
            }
            let wdt = ack_watchdog(&mut cores, || false, || assert_ne!(fired, 0)).unwrap();
            assert_eq!(wdt, fired != 0);
            hold_reset(&mut cores, wdt, || false, || ()).unwrap();
            for (i, core) in cores.iter().enumerate() {
                assert_eq!(core.log.contains(&Write(0x30, 1)), fired & (1 << i) != 0);
                assert!(core.log.contains(&Write(4, 1)));
                assert_eq!(core.log.contains(&Write(0x54, 1)), wdt);
                assert_eq!(core.log.contains(&Read(0x70, Ok(0))), wdt);
                assert!(!core.log.contains(&Write(0, 1)));
            }
        }
    }

    #[test]
    fn recovery_refuses_powered_down_memory_or_bad_window() {
        for off in [0x80, 0x84, 0x2c, 0x94] {
            let mut clk = MockMmio::default();
            clk.regs.insert(off, 1);
            let mut tcm = MockMmio::default();
            let mut image = MockMmio::default();
            assert_eq!(
                restore_memory(&mut clk, &mut tcm, &mut image, &[0; 14]),
                Err(HwError::Io)
            );
            assert!(tcm.log.is_empty() && image.log.is_empty());
        }
        for off in [0x44, 0x48] {
            let mut core = MockMmio::default();
            core.script(off, [Ok(0)]);
            assert_eq!(release_loader(&mut core), Err(HwError::Io));
            assert!(!core.log.contains(&Write(0, 1)));
        }
    }

    #[test]
    fn dvfs_releases_successful_vote_on_error() {
        let mut calls = std::vec::Vec::new();
        let result = with_resource_clock(
            7,
            |fid, req| {
                calls.push((fid, req));
                0
            },
            || Err::<(), _>(HwError::Again),
        );
        assert_eq!(result, Err(HwError::Again));
        assert_eq!(calls, [(0xc200_0232, 7), (0xc200_0232, 0)]);
    }

    #[test]
    fn dvfs_proceeds_without_atf_resource_service() {
        let mut calls = std::vec::Vec::new();
        let result = with_resource_clock(
            7,
            |fid, req| {
                calls.push((fid, req));
                -1
            },
            || 280,
        );
        assert_eq!(result, 280);
        assert_eq!(calls, [(0xc200_0232, 7)]);
    }

    #[test]
    fn recovery_balances_clock_on_boot_failure_and_clears_orphan_spm() {
        let mut calls = std::vec::Vec::new();
        let result = recovery_clock(
            |fid, req| {
                calls.push((fid, req));
                0
            },
            || Err::<(), _>(HwError::Timeout),
        );
        assert_eq!(result, Err(HwError::Timeout));
        assert_eq!(calls, [(0xc2000232, 1), (0xc2000232, 0)]);
        calls.clear();
        recovery_clock(
            |fid, req| {
                calls.push((fid, req));
                -1
            },
            || (),
        );
        assert_eq!(calls, [(0xc2000232, 1)]);
        let mut cfg = MockMmio::default();
        let mut rx: [MockMmio; 4] = Default::default();
        reset_mailboxes(&mut cfg, &mut rx).unwrap();
        assert_eq!(cfg.log, [Write(0x94, 1)]);
        assert!(rx.iter().all(|r| r.log == [Read(0, Ok(0))]));
    }

    #[test]
    fn suspend_samples_all_four_before_clear() {
        for busy in 0..16 {
            let mut cfg = MockMmio::default();
            let mut rx: [MockMmio; 4] = Default::default();
            for (i, reg) in rx.iter_mut().enumerate() {
                if busy & (1 << i) != 0 {
                    reg.regs.insert(0, 1 << 31);
                }
            }
            let result = suspend_noirq(&mut cfg, &mut rx);
            assert!(rx.iter().all(|r| r.log.len() == 1));
            if busy == 0 {
                assert_eq!(result, Ok(()));
                assert_eq!(cfg.log, [Write(0x94, 1)]);
            } else {
                assert_eq!(result, Err(HwError::Busy));
                assert!(cfg.log.is_empty());
            }
        }
    }

    #[test]
    fn wake_request_released_on_ack_error_and_timeout() {
        for enable in [true, false] {
            let req = if enable { 0xa1 } else { 0xa2 };
            for (response, expected) in [
                (Ok(0xa0), Ok(())),
                (Ok(req), Err(HwError::Timeout)),
                (Err(HwError::Io), Err(HwError::Io)),
            ] {
                let mut map = MockRegmap::default();
                map.0.script(0xb14, [Ok(0), response]);
                let mut awake = !enable;
                let mut polls = 0;
                let result = request_awake(&mut map, &mut awake, enable, || {
                    polls += 1;
                    polls < 2
                });
                assert_eq!(result, expected);
                assert_eq!(awake, if expected.is_ok() { enable } else { !enable });
                assert_eq!(
                    map.0.log,
                    [
                        Write(0xb14, req),
                        Read(0xb14, Ok(0)),
                        Read(0xb14, response),
                        Write(0xb18, req)
                    ]
                );
            }
        }
    }

    #[test]
    fn mailbox_boundaries_and_doorbell() {
        let mut base = MockMmio::default();
        let mut tx = MockMmio::default();
        for (pin, len) in [(31, 12), (32, 0), (0, 257), (4, 3), (u32::MAX, 4)] {
            assert_eq!(
                transmit(&mut base, &mut tx, pin, &[0; 257][..len], || panic!()),
                Err(HwError::Invalid)
            );
        }
        assert!(base.log.is_empty() && tx.log.is_empty());
        let mut fenced = false;
        transmit(&mut base, &mut tx, 31, &[1, 2, 3, 4, 5, 6, 7, 8], || {
            fenced = true
        })
        .unwrap();
        assert!(fenced);
        assert_eq!(base.log, [Write(248, 0x04030201), Write(252, 0x08070605)]);
        assert_eq!(tx.log, [Write(0, 1 << 31)]);
    }

    #[test]
    fn pool_ack_even_on_invalid_header() {
        for (id, len, valid) in [
            (0, 0, false),
            (6, 1, false),
            (3, 113, false),
            (5, 112, true),
            (1, 7, true),
        ] {
            let mut base = MockMmio::default();
            let mut rx = MockMmio::default();
            base.regs
                .extend([(136, id), (140, len), (144, 0xabcd), (252, 55)]);
            let mut buf = [0; 112];
            assert_eq!(
                receive_pool(&mut base, &mut rx, &mut buf),
                Ok(valid.then_some((id, len as usize)))
            );
            assert_eq!(rx.log, [Write(0, 1 << 17)]);
            if valid {
                assert_eq!(le32(&buf), 0xabcd);
                assert_eq!(le32(&buf[108..]), if len == 112 { 55 } else { 0 });
            } else {
                assert_eq!(base.log.len(), 2);
            }
        }
    }

    #[test]
    fn boot_pins_do_not_consume_audio() {
        let mut base = MockMmio::default();
        let mut rx = MockMmio::default();
        base.regs
            .extend([(160, SCP_TCM), (120, SCP_TCM), (96, LOGGER_INIT)]);
        assert_eq!(
            receive_boot(&mut base, &mut rx, false, RX_OWNED[0]),
            Ok((Some(SCP_TCM), false))
        );
        assert_eq!(
            receive_boot(&mut base, &mut rx, true, RX_OWNED[2]),
            Ok((Some(SCP_TCM), true))
        );
        assert_eq!(
            rx.log,
            [Write(0, 1 << 20), Write(0, 1 << 15), Write(0, 1 << 12)]
        );
        let frame = logger_frame();
        assert_eq!(le32(&frame), LOGGER_INIT);
        assert_eq!(le32(&frame[4..]), LOGGER_ADDR);
        assert_eq!(le32(&frame[8..]), LOGGER_SIZE);
        assert_eq!(&frame[12..], &[0; 12]);
    }

    #[test]
    fn audio_rx_copies_selected_pin_then_clears_wake() {
        assert!(audio_tx(26, 36) && audio_tx(4, 40));
        assert!(!audio_tx(26, 40) && !audio_tx(4, 36));
        for (id, count, pin) in [(27, 2, 22), (28, 5, 23)] {
            let mut base = MockMmio::default();
            let mut rx = MockMmio::default();
            let mut cfg = MockMmio::default();
            let mut data = [0; 5];
            for i in 0..count {
                base.regs.insert(pin * 8 + 4 * i, 1 + i as u32);
            }
            assert_eq!(
                receive_audio(&mut base, &mut rx, &mut cfg, id, &mut data[..1]),
                Err(HwError::Invalid)
            );
            assert_eq!(
                receive_audio(&mut base, &mut rx, &mut cfg, id, &mut data[..count]),
                Err(HwError::Again)
            );
            assert!(cfg.log.is_empty() && base.log.is_empty());
            rx.regs.insert(0, RX_OWNED[0]);
            receive_audio(&mut base, &mut rx, &mut cfg, id, &mut data[..count]).unwrap();
            assert_eq!(&data[..count], &[1, 2, 3, 4, 5][..count]);
            assert_eq!(rx.log.last(), Some(&Write(0, 1 << pin)));
            assert_eq!(cfg.log, [Write(0x94, 1)]);
        }
    }

    #[test]
    fn query_clocks_and_reply_acceptance() {
        let time = query(0, 8, 0, 123, 456);
        assert_eq!((le64(&time[16..]), le64(&time[24..])), (123, 456));
        let info = query(3, 5, 12, 123, 456);
        assert_eq!(&info[..8], &[3, 5, 0, 0, 12, 0, 0, 0]);
        assert_eq!(&info[8..], &[0; 40]);
        let mut r = Reply {
            reason: MASK,
            seq: 0,
            status: 1,
            bytes: 1,
        };
        assert!(r.accepted(MASK));
        assert!(!r.accepted(UNMASK));
        r.bytes = 2;
        assert!(!r.accepted(MASK));
        r.reason = WRITE_EVENT;
        assert!(r.accepted(WRITE_EVENT));
        r.status = 0;
        assert!(!r.accepted(WRITE_EVENT));
    }

    #[test]
    fn als_provides_elliptic_but_never_invents_optical_proximity() {
        let mut h = Hub::default();
        let mut p = [0; 112];
        for ty in types().filter(|&ty| physical(ty) && ty != 8) {
            p[0] = ty - 1;
            p[8] = b'x';
            h.identity(&p);
        }
        p[0] = 7;
        p[8] = 0;
        h.identity(&p);
        h.discover().unwrap();
        assert!(h.slot(8).is_err());
        assert!(h.slot(89).is_ok());
        assert_eq!(h.present.count_ones(), 25);
        p[8..10].copy_from_slice(b"ir");
        h.identity(&p);
        h.discover().unwrap();
        assert!(h.slot(8).is_ok());
        assert!(h.slot(89).is_ok());
    }

    #[test]
    fn stock_hf_types_and_identity_bounds() {
        let mut h = Hub::default();
        assert_eq!(h.discover(), Err(HwError::NoDev));
        for ty in types().filter(|&ty| physical(ty)) {
            let mut p = [0xff; 112];
            p[0] = ty - 1;
            p[8..12].copy_from_slice(b"imu\0");
            h.identity(&p);
            assert_eq!(&h.streams[h.slot(ty).unwrap()].name[..5], b"imu\0\0");
        }
        h.discover().unwrap();
        let expected = [
            1, 2, 4, 5, 8, 27, 82, 89, 3, 9, 10, 11, 15, 17, 18, 19, 20, 22, 25, 77, 78, 80, 81,
            84, 90, 91,
        ];
        for (i, ty) in expected.into_iter().enumerate() {
            assert_eq!(h.slot(ty), Ok(i));
        }
        assert_eq!(h.present.count_ones(), 26);
        assert_eq!(h.found.count_ones(), 6);
        assert!(h.slot(0).is_err());
    }

    #[test]
    fn screen_off_batches_continuous_even_while_awake() {
        let mut h = Hub::default();
        let req = [
            Request {
                rate: 100,
                latency: 10,
                ..Default::default()
            },
            Request {
                rate: 200,
                latency: 50,
                ..Default::default()
            },
        ];
        assert_eq!(panel_off(1, 5), None);
        assert_eq!(panel_off(0, 6), None);
        for mode in 0..=5 {
            h.power(false, panel_off(0, mode).unwrap());
            assert_eq!(
                h.demand(1, req.into_iter()),
                (200, if mode == 0 { 10 } else { BATCH })
            );
            assert_eq!(h.demand(8, req.into_iter()), (200, 10));
            assert_eq!(h.demand(1, core::iter::empty()), (0, 0));
            assert!(!h.suspended && !h.masked);
        }
        h.power(true, false);
        assert_eq!(h.demand(4, req.into_iter()), (200, BATCH));
        h.power(false, true);
        assert_eq!(h.demand(4, req.into_iter()), (200, BATCH));
        h.power(false, false);
        assert_eq!(h.demand(4, req.into_iter()), (200, 10));
        h.elliptic = 1;
        assert_eq!(h.demand(89, core::iter::empty()), (ON_CHANGE, 0));
    }

    #[test]
    fn masking_and_bounded_retries() {
        let mut h = Hub::default();
        h.power(true, false);
        h.mask_result(true, true);
        assert!(h.masked && !h.needs_unmask());
        assert_eq!(h.retry_delay(), None);
        h.power(false, true);
        assert!(h.needs_unmask());
        h.mask_result(false, false);
        assert!(h.masked && h.mask_dirty && h.needs_unmask());
        for delay in [Some(1000), Some(2000), Some(4000), None] {
            assert_eq!(h.retry_delay(), delay);
        }
        h.mask_result(false, true);
        assert!(!h.needs_unmask());
        h.mask_result(true, false);
        assert!(!h.masked && h.needs_unmask());
    }

    #[test]
    fn reset_replays_only_active_configuration() {
        let mut h = Hub::default();
        h.streams[1].rate = 12;
        h.streams[2].raw = true;
        h.streams[3].cal_len = 24;
        h.mask_result(true, true);
        h.restart();
        assert_eq!((h.dirty, h.raw_dirty, h.cal_dirty), (2, 4, 8));
        assert!(!h.masked && !h.synced && !h.header_live);
    }

    #[test]
    fn producer_fallback_ends_at_first_live_header() {
        let mut h = Hub::default();
        let mut p = [0; 112];
        p[2] = 4;
        put(&mut p[8..], &RECORD.to_le_bytes());
        assert_eq!(h.producer(&p, 12, 0, 0, FIFO), Some(RECORD));
        assert_eq!(h.producer(&p, 12, 0, 2 * RECORD, FIFO), Some(2 * RECORD));
        assert_eq!(h.producer(&p, 12, 0, 0, FIFO), Some(0));
        assert_eq!(h.producer(&p, 12, 0, 1, FIFO), None);
        assert_eq!(h.bad_fifo, 1);
    }

    #[test]
    fn nanohub_filter_spacing_rollover_and_gap() {
        let mut h = Hub::default();
        let mut p = [0; 112];
        p[2] = 4;
        for i in 0..32i64 {
            let now = 1_000_000_000 + i * 10_000_000;
            let stamp = now - i * 1000 - 1000;
            put(&mut p[16..], &stamp.to_le_bytes());
            h.clock(&p, 32, 0, now, 13);
            h.clock(&p, 32, 0, now + 9_999_999, 13);
            assert_eq!(h.syncs, i as u32 + 1);
            assert_eq!(h.offset, (i + (i - 15).max(0)) * 500);
        }
        h.clock(&p, 12, 123, 4_000_000_000, 13);
        assert_eq!(h.offset, 23_500);
        h.clock(&p, 32, 0, 14_000_000_000, 13);
        assert_eq!(h.count, 1);
        assert_eq!(h.offset, 14_000_000_000 - le64(&p[16..]) as i64 - 1000);
        h.restart();
        assert!(!h.synced);
        assert_eq!(h.count, 0);
    }

    #[test]
    fn buffered_data_uses_client_enable_time_and_duplicate_filter() {
        let mut h = Hub {
            present: 1,
            synced: true,
            ..Default::default()
        };
        let mut r = Request {
            rate: 1,
            start_time: 100,
            ..Default::default()
        };
        let mut ring = empty_ring();
        for (stamp, deliver) in [(100, false), (200, true), (200, false), (199, true)] {
            let rec = [0, stamp, 0, 11, 22, 33, 44, 55, 66, 0, 3];
            let (_, e) = h.event(|o| rec[o / 4], 6_000_000_000).unwrap();
            assert_eq!(h.enqueue(&mut r, &mut ring, &e), deliver);
        }
        assert_eq!((h.backwards, h.bad_event), (1, 0));
    }

    #[test]
    fn untimed_calibration_survives_before_clock_sync() {
        let mut h = Hub {
            present: 1,
            ..Default::default()
        };
        let mut rec = [3u32 << 8, 0, 0, 0, 0, 0, 11, 22, 33, 0, 0];
        let (_, event) = h.event(|o| rec[o / 4], 900).unwrap();
        assert_eq!(event[10], 3);
        assert_eq!(le32(&event[12..]), 11);
        assert_eq!((h.bad_event, h.untimed_aux), (0, 1));
        rec[0] = 0;
        assert!(h.event(|o| rec[o / 4], 900).is_none());
        assert_eq!((h.zero_data, h.bad_event), (1, 1));
    }

    #[test]
    fn calibrated_event_and_per_reader_filtering() {
        let mut h = Hub {
            present: 1,
            ..Default::default()
        };
        let mut p = [0; 112];
        p[2] = 1;
        put(&mut p[16..], &10000u64.to_le_bytes());
        put(&mut p[24..], &50u64.to_le_bytes());
        let rec = [0, 10000, 0, 11, 22, 33, 44, 55, 66, 0, 3];
        assert!(h.event(|o| rec[o / 4], 20000).is_none());
        h.clock(&p, 32, 10000, 20000, 63);
        assert_eq!((h.syncs, h.offset), (1, 9000));
        let (_, mut e) = h.event(|o| rec[o / 4], 20000).unwrap();
        assert_eq!(le64(&e), 19000);
        assert_eq!(&e[8..12], &[1, 3, 0, 0]);
        assert_eq!(le32(&e[32..]), 66);
        let mut ring = empty_ring();
        let mut r = Request::default();
        assert!(!h.enqueue(&mut r, &mut ring, &e));
        r.rate = 1;
        assert!(h.enqueue(&mut r, &mut ring, &e));
        assert!(!h.enqueue(&mut r, &mut ring, &e));
        assert_eq!(h.backwards, 1);
        assert_eq!(ring.pop(), Some(e));
        e[10] = 1;
        r.flush = 1;
        assert!(h.enqueue(&mut r, &mut ring, &e));
        assert!(!h.enqueue(&mut r, &mut ring, &e));
        e[10] = 6;
        assert!(!h.enqueue(&mut r, &mut ring, &e));
        r.want = RAW;
        assert!(h.enqueue(&mut r, &mut ring, &e));
    }

    #[test]
    fn ipi_classification_respects_envelope_and_core() {
        let mut msg = interrupt(7, MASK);
        assert_eq!(classify(1, true, true, &msg), Packet::Chre(reply(&msg)));
        msg[11] ^= 1;
        assert_eq!(classify(1, true, true, &msg), Packet::Chre(None));
        assert_eq!(classify(1, true, false, &msg), Packet::Ignore);
        assert_eq!(classify(3, true, true, &[0, 6, 0]), Packet::Ignore);
        assert_eq!(classify(3, true, true, &[0, 6, 0, 0]), Packet::Init);
        assert_eq!(classify(3, true, true, &[0, 6, 1, 0]), Packet::Notice(None));
        assert_eq!(
            classify(3, true, true, &[0, 6, 4, 0, 0, 0, 0, 0, 44, 0, 0, 0]),
            Packet::Notice(Some(44))
        );
        assert_eq!(classify(3, true, true, &[0, 5, 0, 0]), Packet::Response);
        assert_eq!(classify(4, true, true, &[1; 40]), Packet::Audio);
        assert_eq!(classify(4, false, true, &[1; 40]), Packet::Ignore);
        assert_eq!(classify(4, true, true, &[1; 41]), Packet::Ignore);
    }

    #[test]
    fn hf_identity_subscription_and_als_abi() {
        let h = Hub {
            present: u32::MAX,
            ..Default::default()
        };
        let mut p = [0; PACKET];
        let mut requests = [Request::default(); 32];
        let mut als = MockMmio::default();
        for &(ty, gain, name, vendor) in &BOARD {
            p[0] = ty;
            h.ioctl(6, &mut p, &mut requests, true, &mut als, || panic!())
                .unwrap();
            assert_eq!(p[4], ty);
            assert_eq!(le32(&p[8..]), gain);
            assert_eq!(&p[12..12 + name.len()], name);
            assert_eq!(&p[28..28 + vendor.len()], vendor);
        }
        p[0] = 5;
        for (value, mask) in [(1, 0x3c), (0, 0)] {
            p[4] = value;
            for nr in 2..=5 {
                h.ioctl(nr, &mut p, &mut requests, true, &mut als, || panic!())
                    .unwrap();
            }
            assert_eq!(requests[3].want, mask);
        }
        p[100] = 1;
        p[108] = 7;
        p[112] = 99;
        let mut flushed = false;
        h.ioctl(7, &mut p, &mut requests, true, &mut als, || flushed = true)
            .unwrap();
        assert!(flushed);
        assert_eq!(als.regs.get(&296), Some(&99));
        p[100] = 0;
        p[112] = 0;
        h.ioctl(7, &mut p, &mut requests, true, &mut als, || panic!())
            .unwrap();
        assert_eq!((p[106], p[112]), (40, 99));
        p[105] = 61;
        assert_eq!(
            h.ioctl(7, &mut p, &mut requests, true, &mut als, || panic!()),
            Err(EINVAL)
        );
    }
    #[test]
    fn oscillator_search_and_meter_limits() {
        assert_eq!(abist_khz(0), 0);
        assert_eq!(abist_khz(0xffff), 6_655_896);
        assert_eq!(abist_khz(0xabcd_0400), 104_000);
        for ((freq, _, _), code) in ULPOSC.into_iter().zip([1u8, 65, 127]) {
            let target = freq * 1000;
            assert_eq!(
                calibrate(freq, |c| Ok(target + u32::from(c) * 1000
                    - u32::from(code) * 1000
                    + 100)),
                Ok(code)
            );
            for pct in [95, 105] {
                assert!(calibrate(freq, |_| Ok(target * pct / 100)).is_ok());
            }
            for bad in [0, target * 95 / 100 - 1, target * 105 / 100 + 1] {
                assert_eq!(calibrate(freq, |_| Ok(bad)), Err(HwError::Range));
            }
            assert_eq!(
                calibrate(freq, |c| Ok(target + u32::from(c) * 1000)),
                Err(HwError::Range)
            );
            assert_eq!(
                calibrate(freq, |_| Err(HwError::Timeout)),
                Err(HwError::Timeout)
            );
        }
    }

    #[test]
    fn sleep_calibration_and_spm_levels() {
        assert_eq!(sleep_frame(280, 0x47), [7, 0, 0, 0, 0x18, 1, 0x47, 0]);
        assert_eq!(RX_OWNED[0] & (1 << 26), 1 << 26);
        assert_eq!(voltage_level(196), Some(0x10));
        assert_eq!(voltage_level(280), Some(0x204));
        assert_eq!(voltage_level(360), None);
        assert_eq!(voltage_level(416), None);
    }

    #[test]
    fn dvfs_boot_and_voltage_order() {
        use DvfsStep::*;
        for (target, level) in [(196, 0x10), (280, 0x204)] {
            assert_eq!(
                dvfs_step(target, CLK_UNINIT, 0, 0, false),
                Ok(Switch {
                    before: Some(level)
                })
            );
            assert_eq!(dvfs_step(target, target, 0, level, false), Ok(InitExpected));
            assert_eq!(dvfs_step(target, target, target, level, false), Ok(Settled));
            assert_eq!(dvfs_step(target, target, target, level, true), Ok(Wait));
        }
        assert_eq!(
            dvfs_step(280, 196, 196, 0x10, false),
            Ok(Switch {
                before: Some(0x204)
            })
        );
        assert_eq!(
            dvfs_step(196, 280, 280, 0x204, false),
            Ok(Switch { before: None })
        );
        assert_eq!(dvfs_step(360, 196, 196, 0x10, false), Err(HwError::Invalid));
    }

    #[test]
    fn dvfs_late_completion_requires_idle_and_matching_request() {
        use DvfsStep::*;
        assert_eq!(dvfs_step(196, 280, 196, 0x204, true), Ok(Wait));
        assert_eq!(dvfs_step(196, 196, 196, 0x204, true), Ok(Wait));
        assert_eq!(dvfs_step(196, 196, 196, 0x204, false), Ok(SetVoltage(0x10)));
        assert_eq!(dvfs_step(196, 196, 196, 0x10, false), Ok(Settled));
        for busy in [true, false] {
            assert_eq!(dvfs_step(196, 196, 280, 0x204, busy), Err(HwError::Again));
            assert_eq!(dvfs_step(280, 280, 196, 0x204, busy), Err(HwError::Again));
        }
    }

    #[test]
    fn load_policy_and_pending_stream() {
        let mut h = Hub::default();
        assert_eq!(h.target_freq(), 196);
        for ty in [3, 9, 10, 11, 15, 20] {
            let i = index(ty).unwrap();
            h.streams[i].rate = 1;
            assert_eq!(h.target_freq(), 280);
            h.streams[i].rate = 0;
        }
        h.streams[index(8).unwrap()].rate = ON_CHANGE;
        h.streams[0].rate = 51199;
        assert_eq!(h.target_freq(), 196);
        assert_eq!(h.freq_with(Some((1, 1, 1000))), 280);
        assert_eq!(h.target_freq(), 196);
        h.streams[0].rate = 51200;
        assert_eq!(h.target_freq(), 280);
        h.streams[0].latency = 1;
        assert_eq!(h.target_freq(), 196);
        h.streams[1].rate = 1;
        assert_eq!(h.target_freq(), 280);
        h.screen_off = true;
        assert_eq!(h.target_freq(), 196);
        h.screen_off = false;
        h.suspended = true;
        assert_eq!(h.target_freq(), 196);
    }

    #[test]
    fn transport_ack_is_not_payload() {
        for (reason, expected) in [
            (0, Disposition::Wait),
            (2, Disposition::Busy),
            (1, Disposition::Reject),
            (WRITE_EVENT, Disposition::Done),
        ] {
            let r = Reply {
                seq: 42,
                reason,
                bytes: 1,
                status: 1,
            };
            assert_eq!(r.disposition(WRITE_EVENT), expected);
        }
    }

    #[test]
    fn failed_disable_stays_off_for_reconciliation() {
        let mut h = Hub::default();
        let i = index(2).unwrap();
        let old = Request {
            rate: 51200,
            latency: 123,
            stamp: 99,
            flush: 2,
            ..Request::default()
        };
        let mut request = Request { flush: 1, ..old };
        h.streams[i].rate = old.rate;
        h.failed_request(i, &mut request, old, false);
        assert_eq!(
            (request.rate, request.latency, request.stamp, request.flush),
            (0, 0, 0, 1)
        );
        assert_eq!(h.dirty, 1 << i);
        assert_eq!(h.demand(2, [request].into_iter()), (0, 0));
        assert_eq!(h.streams[i].rate, 51200);
        h.failed_request(i, &mut request, old, true);
        assert_eq!(
            (request.rate, request.latency, request.flush),
            (51200, 123, 1)
        );
    }
}
