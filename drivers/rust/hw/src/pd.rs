// SPDX-License-Identifier: GPL-2.0-only
//! TCPCI and SOP policy, independent of kernel types. Time is boot milliseconds.
#![forbid(unsafe_code)]
use crate::hw_traits::{Delay, I2cBus};

pub type Io<T = ()> = Result<T, i32>;
const EIO: i32 = -5;
pub const NODEV: i32 = -19;
pub const ADDRESS: u16 = 0x4e;
pub const PMU_ADDRESS: u16 = 0x34;
use core::cmp::{max, min};

pub const AGAIN: i32 = -11;
pub const BUSY: i32 = -16;
pub const INVALID: i32 = -22;
pub const PROTO: i32 = -71;
pub const UNSUPPORTED: i32 = -95;
pub const RESET: i32 = -104;
pub const TIMEOUT: i32 = -110;
const USB_FLAGS: u32 = (1 << 25) | (1 << 24);
const MI: u16 = 0x2717;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Role {
    #[default]
    Open,
    Sink,
    Source,
    Audio,
    Debug,
}

#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Cc {
    pub role: Role,
    pub reverse: bool,
    pub ra: bool,
    pub ma: u32,
}

pub fn decode_cc(status: u8, control: u8) -> Cc {
    use Role::*;
    let (a, b) = (status & 3, (status >> 2) & 3);
    let sink = if control & 0x40 != 0 {
        status & 0x10 != 0
    } else {
        control & 3 == 2 || (control >> 2) & 3 == 2
    };
    let mut cc = Cc::default();
    if status & 0x20 != 0 {
        return cc;
    }
    if sink {
        cc.role = match (a, b) {
            (0, 0) => Open,
            (0, _) | (_, 0) => Sink,
            _ => Debug,
        };
        cc.reverse = b > a;
        cc.ma = match max(a, b) {
            3 => 3000,
            2 => 1500,
            1 => 500,
            _ => 0,
        };
    } else {
        cc.role = match (a, b) {
            (1, 1) => Audio,
            (2, 2) => Debug,
            (2, 0..=1) | (0..=1, 2) => Source,
            _ => Open,
        };
        cc.reverse = b == 2;
        cc.ra = cc.role == Source && (a == 1 || b == 1);
    }
    cc
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Objects {
    pub words: [u32; 7],
    pub count: u8,
}

impl Objects {
    pub fn from(words: &[u32]) -> Self {
        let mut out = Self::default();
        for (dst, src) in out.words.iter_mut().zip(words) {
            *dst = *src;
            out.count = out.count.wrapping_add(1);
        }
        out
    }

    pub fn iter(&self) -> impl Iterator<Item = u32> + '_ {
        self.words
            .get(..self.count as usize)
            .unwrap_or(&self.words)
            .iter()
            .copied()
    }

    pub fn uvdm(header: u32, data: &[u32]) -> Result<Self, i32> {
        if header & 0x8000 != 0 || data.len() > 6 {
            return Err(INVALID);
        }
        let mut out = Self::from(&[header]);
        for (dst, src) in out.words.iter_mut().skip(1).zip(data) {
            *dst = *src;
            out.count = out.count.wrapping_add(1);
        }
        Ok(out)
    }

    fn matches(&self, header: u32) -> bool {
        self.count != 0 && (self.words[0] ^ header) & 0xffff_80ff == 0
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Contract {
    pub position: u32,
    pub mv: u32,
    pub ma: u32,
    pub lo: u32,
    pub hi: u32,
    pub limit: u32,
    pub pps: bool,
}

fn fixed(pdo: u32) -> Option<(u32, u32)> {
    let mv = ((pdo >> 10) & 1023) * 50;
    let ma = (pdo & 1023) * 10;
    (pdo >> 30 == 0 && mv != 0 && ma != 0).then_some((mv, ma))
}

fn pps(pdo: u32) -> Option<(u32, u32, u32)> {
    let lo = ((pdo >> 8) & 255) * 100;
    let hi = ((pdo >> 17) & 255) * 100;
    let ma = (pdo & 127) * 50;
    (pdo >> 28 == 12 && lo > 0 && lo <= hi && ma != 0).then_some((lo, hi, ma))
}

impl Contract {
    pub fn typec(ma: u32) -> Self {
        Self {
            mv: 5000,
            lo: 5000,
            hi: 5000,
            ma,
            limit: ma,
            ..Self::default()
        }
    }

    fn rdo(self, floor_mw: u32) -> u32 {
        let mismatch = u32::from(self.mv.wrapping_mul(self.ma) / 1000 < floor_mw) << 26;
        let fields = if self.pps {
            (self.mv / 20) << 9 | (self.ma / 50)
        } else {
            (self.ma / 10) << 10 | (self.ma / 10)
        };
        self.position << 28 | USB_FLAGS | mismatch | fields
    }
}

#[derive(Clone, Copy)]
pub struct Board {
    pub sink: Objects,
    pub source: u32,
    pub verified_ma: u32,
    pub floor_mw: u32,
}

impl Board {
    pub fn valid(&self) -> bool {
        fixed(self.source) == Some((5000, 1500))
            && matches!(fixed(self.sink.words[0]), Some((5000, _)))
    }

    fn select_fixed(&self, caps: Objects) -> Result<Contract, i32> {
        if !matches!(fixed(caps.words[0]), Some((5000, _))) {
            return Err(PROTO);
        }
        let mut best = None;
        let mut score = (0, 0);
        let mut last = 0;
        for (i, pdo) in (0..7).zip(caps.iter()) {
            if pdo >> 30 != 0 {
                continue;
            }
            let (mv, available) = fixed(pdo).ok_or(PROTO)?;
            if mv <= last {
                return Err(PROTO);
            }
            last = mv;
            for (v, limit) in self.sink.iter().filter_map(fixed) {
                let ma = min(available, limit);
                let rank = (mv.wrapping_mul(ma), mv);
                if mv == v && rank > score {
                    score = rank;
                    best = Some(Contract {
                        position: (i as u32).wrapping_add(1),
                        mv,
                        ma,
                        lo: mv,
                        hi: mv,
                        limit: ma,
                        pps: false,
                    });
                }
            }
        }
        best.ok_or(UNSUPPORTED)
    }

    fn select_pps(&self, caps: Objects, mi: bool, mv: u32, ma: u32) -> Result<Contract, i32> {
        let mut best = None;
        let mut score = 0;
        for (i, pdo) in (1..7).zip(caps.iter().skip(1)) {
            let Some((low, high, available)) = pps(pdo) else {
                continue;
            };
            for (l, h, local) in self.sink.iter().filter_map(pps) {
                let (lo, hi) = (max(l, low), min(h, high));
                if mv < lo || mv > hi {
                    continue;
                }
                // mi_adapter is set only after the post-verification refresh
                // completes. Rank the full rating even on the first small RDO.
                let rated = mi && self.verified_ma != 0 && high <= 11000 && available >= 2000;
                let limit = min(
                    available,
                    if rated {
                        min(6200, self.verified_ma)
                    } else {
                        local
                    },
                );
                let requested = min(ma, limit) / 50 * 50;
                let rank = if rated {
                    hi.wrapping_mul(limit)
                } else {
                    mv.wrapping_mul(requested)
                };
                if rank > score && requested != 0 {
                    score = rank;
                    best = Some(Contract {
                        position: (i as u32).wrapping_add(1),
                        mv: mv / 20 * 20,
                        ma: requested,
                        lo,
                        hi,
                        limit,
                        pps: true,
                    });
                }
            }
        }
        let mut c = best.ok_or(UNSUPPORTED)?;
        // Match TCPM's operating sink floor. Raise current first, then
        // voltage if necessary, keeping both in this particular APDO.
        let floor = self.floor_mw.saturating_mul(1000);
        let steps =
            |step: u32| (floor / step).saturating_add(u32::from(!floor.is_multiple_of(step)));
        if c.mv.wrapping_mul(c.ma) < floor {
            let step = c.mv.saturating_mul(50).max(1);
            c.ma = min(c.limit / 50, steps(step)) * 50;
            let step = c.ma.saturating_mul(20).max(1);
            c.mv = max(c.mv, steps(step).saturating_mul(20));
            if c.mv > c.hi {
                return Err(INVALID);
            }
        }
        Ok(c)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Message {
    pub header: u16,
    pub data: Objects,
}

impl Message {
    pub fn decode(prefix: [u8; 4], bytes: &[u8]) -> Result<Self, i32> {
        let [size, frame, l, h] = prefix;
        let header = u16::from_le_bytes([l, h]);
        let count = (h >> 4) & 7;
        if frame != 0 || size != 3 + count * 4 || bytes.len() != usize::from(count) * 4 {
            return Err(PROTO);
        }
        let mut data = Objects {
            count,
            ..Objects::default()
        };
        for (dst, word) in data.words.iter_mut().zip(bytes.as_chunks::<4>().0) {
            *dst = u32::from_le_bytes(*word);
        }
        Ok(Self { header, data })
    }

    pub fn encode(self, out: &mut [u8; 31]) -> usize {
        out[0] = 2u8.wrapping_add(self.data.count.wrapping_mul(4));
        [out[1], out[2]] = self.header.to_le_bytes();
        for (chunk, word) in out[3..]
            .as_chunks_mut::<4>()
            .0
            .iter_mut()
            .zip(self.data.iter())
        {
            chunk.copy_from_slice(&word.to_le_bytes());
        }
        usize::from(out[0]) + 1
    }

    fn ext_identity(self) -> Result<(u16, u16), i32> {
        let ext = self.data.words[0] as u16;
        let len = ext & 511;
        // Source_Cap_Extended fits chunk zero. Reject chunk requests,
        // noninitial chunks and truncated payloads (including short VID/PID).
        if ext & 0x7c00 != 0 || len < 4 || len + 2 > u16::from(self.data.count) * 4 {
            return Err(PROTO);
        }
        Ok(((self.data.words[0] >> 16) as u16, self.data.words[1] as u16))
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Command {
    DrSwap(bool),
    Refresh(bool),
    Extended,
    Vendor(Objects),
    Online(u32),
    Voltage(u32),
    Current(u32),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Phase {
    Idle,
    WaitCaps,
    ProbeCaps,
    ResetCaps,
    Refresh,
    Accept,
    PowerReady,
    Extended,
    Vendor(u32),
    Identity,
    Svids,
    SoftAccept,
    SoftReply,
    Swap,
    SwapSend,
    Advertise,
    Supply,
    Supplied,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Action {
    None,
    Send(Message),
    HardReset,
}

pub struct Pd {
    pub board: Board,
    pub caps: Objects,
    pub active: Contract,
    pub source: bool,
    pub host: bool,
    pub revision: u16,
    pub verified: bool,
    pub extended: (u16, u16),
    pub identity: (u16, u16),
    pub deadline: u64,
    pub reply: Objects,
    pub result: Option<i32>,
    pub busy: bool,
    pub connected: bool,
    pending: Contract,
    phase: Phase,
    rx_id: Option<u16>,
    tx_id: u16,
    tx_deadline: u64,
    command: Option<Command>,
    discover: bool,
    keepalive: u64,
    attempts: u8,
    sink_tx_ng: bool,
}

impl Pd {
    pub fn new(board: Board, cc: Cc, now: u64) -> Self {
        let source = cc.role == Role::Source;
        let sink = cc.role == Role::Sink;
        Self {
            board,
            caps: Objects::default(),
            source,
            host: source,
            revision: 2,
            verified: false,
            extended: (0, 0),
            identity: (0, 0),
            reply: Objects::default(),
            result: None,
            active: if sink {
                Contract::typec(cc.ma)
            } else {
                Contract::default()
            },
            pending: Contract::default(),
            busy: false,
            connected: false,
            phase: if source {
                Phase::Advertise
            } else if sink {
                Phase::WaitCaps
            } else {
                Phase::Idle
            },
            deadline: now.saturating_add(if source { 30 } else { 465 }),
            rx_id: None,
            tx_id: 0,
            tx_deadline: 0,
            command: None,
            discover: sink,
            keepalive: u64::MAX,
            attempts: 0,
            sink_tx_ng: false,
        }
    }

    pub fn ready(&self) -> bool {
        self.active.position != 0 && self.phase == Phase::Idle && !self.busy
    }

    pub fn supports_pps(&self) -> bool {
        self.revision == 2 && self.caps.iter().any(|p| pps(p).is_some())
    }

    // After an explicit PD3 contract the source uses Rp 1.5 A to reserve
    // the wire. Replies to an incoming AMS are always permitted.
    pub fn update_rp(&mut self, ma: u32) {
        self.sink_tx_ng = !self.source && self.revision == 2 && ma == 1500;
    }

    pub fn next(&self) -> u64 {
        if self.busy {
            self.tx_deadline
        } else if self.phase != Phase::Idle {
            self.deadline
        } else if self.discover && self.ready() && !self.sink_tx_ng {
            min(self.deadline, self.keepalive)
        } else {
            self.keepalive
        }
    }

    fn state(&mut self, phase: Phase, now: u64, ms: u64) {
        self.phase = phase;
        self.deadline = now.saturating_add(ms);
    }

    fn send(&mut self, kind: u16, data: Objects, now: u64) -> Action {
        let header = kind
            | (u16::from(self.host) << 5)
            | (self.revision << 6)
            | (u16::from(self.source) << 8)
            | (self.tx_id << 9)
            | (u16::from(data.count) << 12);
        self.busy = true;
        self.tx_deadline = now.saturating_add(30);
        Action::Send(Message { header, data })
    }

    fn ctrl(&mut self, kind: u16, now: u64) -> Action {
        self.send(kind, Objects::default(), now)
    }

    fn request(&mut self, next: Contract, now: u64) -> Action {
        self.pending = next;
        self.state(Phase::Accept, now, 30);
        self.send(2, Objects::from(&[next.rdo(self.board.floor_mw)]), now)
    }

    pub fn start(&mut self, cmd: Command, now: u64) -> Result<Action, i32> {
        if self.active.position == 0 || (self.source && !matches!(cmd, Command::DrSwap(_))) {
            return Err(AGAIN);
        }
        if !self.ready() || self.command.is_some() {
            return Err(BUSY);
        }
        if self.sink_tx_ng && !(cmd == Command::Extended && self.extended.0 != 0) {
            return Err(BUSY);
        }
        self.reply = Objects::default();
        self.result = None;
        let action = match cmd {
            Command::DrSwap(host) => {
                if self.host == host {
                    self.result = Some(0);
                    return Ok(Action::None);
                }
                self.state(Phase::SwapSend, now, 30);
                self.ctrl(9, now)
            }
            Command::Vendor(data) => {
                self.state(Phase::Vendor(data.words[0]), now, 500);
                self.send(15, data, now)
            }
            Command::Extended => {
                if self.extended.0 != 0 {
                    self.result = Some(0);
                    return Ok(Action::None);
                }
                if self.revision != 2 {
                    return Err(UNSUPPORTED);
                }
                self.state(Phase::Extended, now, 500);
                self.ctrl(17, now)
            }
            Command::Refresh(_) => {
                if self.active.pps {
                    return Err(AGAIN);
                }
                self.state(Phase::Refresh, now, 30);
                self.ctrl(7, now)
            }
            Command::Online(1) => {
                if !self.active.pps {
                    self.result = Some(0);
                    return Ok(Action::None);
                }
                self.request(self.board.select_fixed(self.caps)?, now)
            }
            _ => {
                if !self.supports_pps() {
                    return Err(UNSUPPORTED);
                }
                let a = self.active;
                let (v, i) = match cmd {
                    Command::Online(2) => (a.mv, a.ma),
                    Command::Voltage(v) if a.pps => (v, a.ma),
                    Command::Current(i) if a.pps => (a.mv, i),
                    _ => return Err(INVALID),
                };
                let next = self.board.select_pps(self.caps, self.verified, v, i)?;
                if matches!(cmd, Command::Current(_)) && i > next.limit {
                    return Err(INVALID);
                }
                self.request(next, now)
            }
        };
        self.command = Some(cmd);
        Ok(action)
    }

    fn finish(&mut self, status: i32, now: u64) -> Action {
        if self.command.take().is_some() {
            self.result = Some(status);
        }
        self.state(Phase::Idle, now, 45);
        Action::None
    }

    pub fn revoke(&mut self, now: u64) {
        self.verified = false;
        if matches!(self.command, Some(Command::Refresh(_))) {
            self.command = Some(Command::Refresh(false));
        }
        if self.active.pps {
            self.keepalive = now;
        }
    }

    fn advertise(&mut self, now: u64) -> Action {
        self.state(Phase::Advertise, now, 150);
        self.attempts = self.attempts.saturating_add(1);
        self.send(1, Objects::from(&[self.board.source]), now)
    }

    fn after_soft_reset(&mut self, now: u64) -> Action {
        if self.source {
            self.advertise(now)
        } else {
            self.state(Phase::ResetCaps, now, 465);
            Action::None
        }
    }

    pub fn soft_reset(&mut self, now: u64) -> Action {
        self.finish(RESET, now);
        self.tx_id = 0;
        self.rx_id = None;
        self.state(Phase::SoftAccept, now, 30);
        self.ctrl(13, now)
    }

    // TCPC_TX_SUCCESS means the PHY received GoodCRC with our MessageID.
    // Only then may the SOP counter advance. A hard reset starts a new Pd.
    pub fn transmitted(&mut self, success: bool, now: u64) -> Action {
        if !self.busy {
            return Action::None;
        }
        self.busy = false;
        if !success {
            return match self.phase {
                Phase::Advertise if self.active.position == 0 => Action::None,
                Phase::ProbeCaps
                | Phase::Identity
                | Phase::Svids
                | Phase::Extended
                | Phase::Vendor(_)
                | Phase::SwapSend
                | Phase::Refresh => self.finish(AGAIN, now),
                Phase::SoftReply | Phase::SoftAccept | Phase::Supply | Phase::Supplied => {
                    Action::HardReset
                }
                _ => self.soft_reset(now),
            };
        }
        self.tx_id = self.tx_id.wrapping_add(1) & 7;
        match self.phase {
            Phase::SoftReply => self.after_soft_reset(now),
            Phase::Swap => {
                self.host = !self.host;
                self.finish(0, now)
            }
            Phase::Supplied => {
                self.active = self.pending;
                self.finish(0, now)
            }
            Phase::ProbeCaps
            | Phase::Accept
            | Phase::Refresh
            | Phase::SwapSend
            | Phase::SoftAccept => {
                self.deadline = now.saturating_add(30);
                Action::None
            }
            _ => Action::None,
        }
    }

    pub fn receive(&mut self, msg: Message, now: u64) -> Action {
        let h = msg.header;
        let kind = h & 31;
        let data = msg.data;
        let id = (h >> 9) & 7;
        let rev = (h >> 6) & 3;
        let ext = h & 0x8000 != 0;
        if rev == 0 || rev == 3 || (h & 0x100 != 0) == self.source {
            return Action::None;
        }
        if !ext && data.count == 0 && kind == 1 {
            return Action::None;
        }
        if !ext && data.count == 0 && kind == 13 {
            self.finish(RESET, now);
            self.tx_id = 0;
            self.rx_id = None;
            self.state(Phase::SoftReply, now, 30);
            return self.ctrl(3, now);
        }
        // A peer can start its swap before our TX completion interrupt.
        if !ext
            && data.count == 0
            && kind == 9
            && self.phase == Phase::SwapSend
            && self.rx_id != Some(id)
        {
            return self.soft_reset(now);
        }
        if self.busy || self.rx_id == Some(id) {
            return Action::None;
        }
        self.rx_id = Some(id);
        self.revision = min(self.revision, rev);
        if ext {
            if kind == 1 && self.phase == Phase::Extended {
                return match msg.ext_identity() {
                    Ok(pair) => {
                        self.extended = pair;
                        self.finish(0, now)
                    }
                    Err(e) => self.finish(e, now),
                };
            }
        } else if data.count != 0 {
            match kind {
                1 if !self.source => {
                    let Ok(next) = self.board.select_fixed(data) else {
                        self.finish(PROTO, now);
                        return self.soft_reset(now);
                    };
                    if self.phase != Phase::Refresh {
                        self.finish(AGAIN, now);
                    }
                    self.caps = data;
                    return self.request(next, now);
                }
                2 if self.source && data.count == 1 => {
                    let rdo = data.words[0];
                    let op = ((rdo >> 10) & 1023) * 10;
                    let peak = (rdo & 1023) * 10;
                    if rdo >> 28 != 1
                        || op == 0
                        || op > 1500
                        || (peak > 1500 && rdo & (1 << 26) == 0)
                    {
                        return self.ctrl(4, now);
                    }
                    self.pending = Contract {
                        position: 1,
                        ..Contract::typec(op)
                    };
                    self.state(Phase::Supply, now, 25);
                    return self.ctrl(3, now);
                }
                15 => {
                    let vdo = data.words[0];
                    if let Phase::Vendor(header) = self.phase {
                        if data.matches(header) {
                            self.reply = data;
                            return self.finish(0, now);
                        }
                        return Action::None;
                    }
                    if vdo & 0xffff_8000 == 0xff00_8000 && vdo & 0xc0 == 0x40 {
                        if self.phase == Phase::Identity && vdo & 31 == 1 && data.count >= 4 {
                            self.identity = (data.words[1] as u16, data.words[3] as u16);
                            self.state(Phase::Svids, now, 45);
                            return self.send(15, Objects::from(&[0xff00_a002]), now);
                        }
                        if self.phase == Phase::Svids && vdo & 31 == 2 {
                            if data
                                .iter()
                                .skip(1)
                                .any(|x| x as u16 == MI || (x >> 16) as u16 == MI)
                            {
                                self.identity.0 = MI;
                            }
                            return self.finish(0, now);
                        }
                    }
                    if vdo & 0x8000 != 0 && vdo & 0xc0 != 0 {
                        if matches!(self.phase, Phase::Identity | Phase::Svids) {
                            return self.finish(UNSUPPORTED, now);
                        }
                        return Action::None;
                    }
                }
                _ => {}
            }
        } else {
            match kind {
                3 if self.phase == Phase::SwapSend => {
                    self.host = !self.host;
                    return self.finish(0, now);
                }
                3 if self.phase == Phase::SoftAccept => return self.after_soft_reset(now),
                3 if self.phase == Phase::Accept => {
                    self.state(Phase::PowerReady, now, 500);
                    return Action::None;
                }
                6 if self.phase == Phase::PowerReady => {
                    self.active = self.pending;
                    self.connected |= self.revision == 2;
                    if let Some(Command::Refresh(mi)) = self.command {
                        self.verified = mi && self.connected;
                    }
                    self.keepalive = if self.active.pps
                        && !self.verified
                        && self
                            .board
                            .select_pps(self.caps, false, self.active.mv, self.active.ma)
                            .is_ok_and(|c| c.limit < self.active.limit)
                    {
                        // Revocation raced a previously transmitted Xiaomi RDO.
                        now
                    } else if self.active.pps {
                        now.saturating_add(9000)
                    } else {
                        u64::MAX
                    };
                    return self.finish(0, now);
                }
                4 | 12 | 16 => {
                    if self.phase == Phase::SoftAccept {
                        return Action::HardReset;
                    }
                    if self.active.pps && self.phase != Phase::SwapSend {
                        self.keepalive = now.saturating_add(100);
                    }
                    return self.finish(if kind == 12 { AGAIN } else { UNSUPPORTED }, now);
                }
                7 => return self.send(1, Objects::from(&[self.board.source]), now),
                8 => return self.send(4, self.board.sink, now),
                9 if self.ready() => {
                    self.state(Phase::Swap, now, 30);
                    return self.ctrl(3, now);
                }
                9..=11 => return self.ctrl(4, now),
                3 | 6 => return Action::None,
                _ => {}
            }
        }
        if self.phase == Phase::Idle {
            self.ctrl(if self.revision == 2 { 16 } else { 4 }, now)
        } else {
            Action::None
        }
    }

    pub fn tick(&mut self, now: u64) -> Action {
        if now < self.next() {
            return Action::None;
        }
        if self.busy {
            return self.transmitted(false, now);
        }
        match self.phase {
            Phase::Advertise if self.attempts < 50 => self.advertise(now),
            Phase::Supply => {
                self.state(Phase::Supplied, now, 30);
                self.ctrl(6, now)
            }
            Phase::Accept | Phase::PowerReady | Phase::SoftAccept => Action::HardReset,
            // LK may have consumed every advertisement. Probe once per
            // attach. A failed or discarded TX leaves Rp and VBUS alone.
            Phase::WaitCaps => {
                self.state(Phase::ProbeCaps, now, 30);
                self.ctrl(7, now)
            }
            // GoodCRC but no response: the source may remember LK's
            // MessageID 0 and have discarded our request as a duplicate.
            Phase::ProbeCaps => self.soft_reset(now),
            Phase::ResetCaps if self.active.position != 0 => Action::HardReset,
            Phase::Idle if self.active.pps && now >= self.keepalive => {
                if self.sink_tx_ng {
                    self.keepalive = now.saturating_add(20);
                    return Action::None;
                }
                let a = self.active;
                match self.board.select_pps(self.caps, self.verified, a.mv, a.ma) {
                    Ok(next) => self.request(next, now),
                    Err(_) => Action::HardReset,
                }
            }
            Phase::Idle if self.discover && self.ready() => {
                self.discover = false;
                if self.revision == 2 || self.host {
                    self.state(Phase::Identity, now, 45);
                    self.send(
                        15,
                        Objects::from(&[if self.revision == 2 {
                            0xff00_a001
                        } else {
                            0xff00_8001
                        }]),
                        now,
                    )
                } else {
                    Action::None
                }
            }
            _ => self.finish(TIMEOUT, now),
        }
    }
}

pub struct Tcpc<B>(pub B);
pub const RX: u16 = 1 << 2;
pub const HARD: u16 = 1 << 3;
pub const TX: u16 = 0x70;
pub const SUCCESS: u16 = 0x40;
pub const OVERFLOW: u16 = 1 << 10;
pub const FAULT: u16 = 0x8200;
const ALERT: u8 = 0x10;
const MASK: u8 = 0x12;
const CONTROL: u8 = 0x19;
const ROLE: u8 = 0x1a;
const POWER: u8 = 0x1c;
const COMMAND: u8 = 0x23;
const DETECT: u8 = 0x2f;
const TRANSMIT: u8 = 0x50;

impl<B: I2cBus + Delay> Tcpc<B> {
    fn read(&mut self, reg: u8) -> Io<u8> {
        let mut value = [0];
        self.block(reg, &mut value)?;
        Ok(value[0])
    }
    fn word(&mut self, reg: u8) -> Io<u16> {
        let mut value = [0; 2];
        self.block(reg, &mut value)?;
        Ok(u16::from_le_bytes(value))
    }
    fn block(&mut self, reg: u8, buf: &mut [u8]) -> Io {
        self.0
            .write_read(ADDRESS, &[reg], buf)
            .map_err(|e| e.to_errno())
    }
    fn write(&mut self, reg: u8, value: u8) -> Io {
        self.0
            .write(ADDRESS, &[reg, value])
            .map_err(|e| e.to_errno())
    }
    fn write16(&mut self, reg: u8, value: u16) -> Io {
        let [lo, hi] = value.to_le_bytes();
        self.0
            .write(ADDRESS, &[reg, lo, hi])
            .map_err(|e| e.to_errno())
    }
    fn update(&mut self, reg: u8, mask: u8, value: u8) -> Io {
        let old = self.read(reg)?;
        self.write(reg, (old & !mask) | (value & mask))
    }
    pub fn identify(&mut self) -> Io {
        if self.word(0)? != 0x29cf || self.word(2)? != 0x6360 {
            return Err(NODEV);
        }
        Ok(())
    }
    pub fn init(&mut self) -> Io {
        self.write(0xa0, 1)?;
        self.0.delay_us(1000);
        self.write16(MASK, 0)?;
        for (reg, value) in [
            (ROLE, 0x0a),
            (0xa1, 10),
            (0xa2, 4),
            (POWER, 0x70),
            // Stock BMC PHY, VCONN OC, HILOCC filter and watchdog interval.
            (0x80, 0x70),
            (0x81, 0x3a),
            (0x82, 0x82),
            (0x86, 0x36),
            (0xca, 0x60),
            (0xcb, 0x3c),
            (0xce, 0xe8),
            (0x8c, 0x41),
            (0xda, 0x0a),
            (0xbe, 7),
            (0xbf, 0),
            (0x8f, 0x7a),
            (0x14, 4),
            (0x15, 2),
            (0x16, 0),
            (COMMAND, 0x33),
        ] {
            self.write(reg, value)?;
        }
        self.write16(0xa3, 330)?;
        self.update(0xcf, 0x80, 0x80)?;
        for i in 0..5u8 {
            self.write(
                0x91 + i,
                match i {
                    0 => 9,
                    1 => 0x17,
                    _ => 0,
                },
            )?;
            self.write(0x96 + i, 0xff)?;
        }
        self.ack(0xffff)?;
        self.drp()
    }
    pub fn enable(&mut self) -> Io {
        self.write16(MASK, FAULT | OVERFLOW | 0x087f)
    }
    pub fn alerts(&mut self) -> Io<u16> {
        self.word(ALERT)
    }
    pub fn ack(&mut self, bits: u16) -> Io {
        self.write16(ALERT, bits)
    }
    pub fn cc(&mut self) -> Io<Cc> {
        Ok(decode_cc(self.read(0x1d)?, self.read(ROLE)?))
    }
    pub fn vbus(&mut self) -> Io<bool> {
        let status = self.read(0x1e)?;
        if status & 0x40 != 0 {
            return Err(EIO);
        }
        Ok(status & 4 != 0)
    }
    pub fn safe_zero(&mut self) -> Io<bool> {
        Ok(!self.vbus()? && self.read(0x9b)? & 2 != 0)
    }

    pub fn faults(&mut self, flags: u16) -> Io<bool> {
        let mut fault = false;
        if flags & 0x200 != 0 {
            let bits = self.read(0x1f)?;
            self.write(0x1f, bits)?;
            fault = bits != 0;
        }
        if flags & 0x8000 != 0 {
            for (reg, mask) in [(0x96, 8), (0x97, 0x17)] {
                let bits = self.read(reg)?;
                fault |= bits & mask != 0;
                self.write(reg, bits)?;
            }
        }
        Ok(fault)
    }

    fn vconn(&mut self, on: bool) -> Io {
        if on {
            self.update(0xe2, 0x18, 0x18)?;
            self.update(0xe3, 0x80, 0x80)?;
            self.0.delay_us(20);
            if self.read(0x9b)? & 8 != 0 || self.read(0x9c)? & 0x17 != 0 {
                return Err(EIO);
            }
            self.write(POWER, 0x71)
        } else {
            self.write(POWER, 0x70)?;
            self.update(0xe2, 0x18, 0)?;
            self.update(0xe3, 0x80, 0)
        }
    }

    pub fn rx_off(&mut self) -> Io {
        self.write(DETECT, 0)?;
        self.update(0x89, 2, 0)?;
        self.0.delay_us(1000);
        self.update(0x89, 2, 2)?;
        self.write(0x87, 0x88)?;
        self.write(0x88, 0x10)
    }
    pub fn drp(&mut self) -> Io {
        self.rx_off()?;
        self.vconn(false)?;
        // Enabling the watchdog while asleep would reset the TCPC during
        // suspend. Arm it only while actually sourcing, with 100 ms checks.
        self.write(CONTROL, 0x40)?;
        self.write(ROLE, 0x5a)?; // DRP, start Rd/Rd, Rp 1.5 A.
        self.update(0xec, 0xc0, 0x40)?;
        self.write(0x8f, 0x72)?; // shipping disabled, wake, no auto-idle
        self.write(0x90, 0x9e)?;
        self.write(COMMAND, 0x99)
    }
    pub fn try_role(&mut self, sink: bool) -> Io {
        self.write(0x90, 0x87)?;
        self.write(0x8f, 0x7a)?;
        self.update(0xec, 0xc0, 0xc0)?;
        self.write(ROLE, if sink { 0x0a } else { 0x15 })
    }
    pub fn sink_tx_ok(&mut self, ok: bool) -> Io {
        self.update(ROLE, 0x30, if ok { 0x20 } else { 0x10 })
    }
    pub fn reset_power(&mut self) -> Io {
        self.update(CONTROL, 0x20, 0)?;
        self.vconn(false)?;
        self.rx_off()
    }
    pub fn attach(&mut self, cc: Cc) -> Io {
        self.write(0x90, 0x87)?;
        self.write(0x8f, 0x7a)?;
        self.update(0xec, 0xc0, 0xc0)?;
        let source = cc.role == Role::Source;
        self.write(
            CONTROL,
            u8::from(cc.reverse) | if source { 0x20 } else { 0 },
        )?;
        let role = match cc.role {
            Role::Sink => {
                if cc.reverse {
                    0x0b
                } else {
                    0x0e
                }
            }
            Role::Source => {
                if cc.reverse {
                    0x17
                } else {
                    0x1d
                }
            }
            Role::Audio | Role::Debug => {
                if cc.ma == 0 {
                    0x15
                } else {
                    0x0a
                }
            }
            Role::Open => return Err(INVALID),
        };
        self.write(ROLE, role)?;
        self.vconn(source && cc.ra)
    }
    // The controller sends GoodCRC in hardware using MSG_HDR_INFO.
    pub fn header(&mut self, pd: &Pd) -> Io {
        self.write(
            0x2e,
            (u8::from(pd.host) << 3) | ((pd.revision as u8) << 1) | u8::from(pd.source),
        )
    }
    pub fn receive(&mut self, pd: &Pd) -> Io {
        self.write(0x87, 0xca)?;
        self.write(0x88, 0x54)?;
        self.header(pd)?;
        self.write(DETECT, 0x21)
    }
    pub fn read_message(&mut self) -> Io<Message> {
        let mut prefix = [0; 4];
        self.block(0x30, &mut prefix)?;
        let mut payload = [0; 28];
        let n = prefix[0].checked_sub(3).ok_or(PROTO)?;
        let data = payload.get_mut(..usize::from(n)).ok_or(PROTO)?;
        if n != 0 {
            self.block(0x34, data)?;
        }
        Message::decode(prefix, data)
    }
    pub fn send(&mut self, msg: Message) -> Io {
        let mut frame = [0; 32];
        frame[0] = 0x51;
        let mut bytes = [0; 31];
        let len = msg.encode(&mut bytes);
        if len > bytes.len() {
            return Err(PROTO);
        }
        frame[1..][..len].copy_from_slice(&bytes[..len]);
        self.0
            .write(ADDRESS, &frame[..=len])
            .map_err(|e| e.to_errno())?;
        self.write(
            TRANSMIT,
            if msg.header & 0xc0 == 0x80 {
                2 << 4
            } else {
                3 << 4
            },
        )
    }
    pub fn hard_reset(&mut self) -> Io {
        self.write(TRANSMIT, 5)
    }

    fn reboot_detach(&mut self) -> Io {
        self.write(ROLE, 0x4a)?;
        self.update(0xec, 0xc0, 0x40)?;
        self.write(COMMAND, 0x99)?;
        self.write(ROLE, 0x0f)?;
        self.update(0xec, 0xc0, 0xc0)?;
        self.write(0xbf, 0x84)?; // final transaction; reset at 62.5 ms
        self.0.delay_us(80000);
        Ok(())
    }
    pub fn stop(&mut self, shutdown: bool) {
        let _ = self.write16(MASK, 0);
        let _ = self.rx_off();
        let _ = self.vconn(false);
        let _ = self.write(CONTROL, 0);
        if shutdown && (self.reboot_detach().is_ok() || self.write(0xa0, 1).is_ok()) {
            return;
        }
        let _ = self.write(ROLE, 0x0a);
    }
}

/// Callbacks run under the port lock. Only the outer shell may block waiting
/// for a transaction. All deadlines are absolute boot milliseconds.
pub trait Platform {
    fn now(&self) -> u64;
    fn bump(&self);
    fn wake_for(&self, ms: u32);
    fn power(&self, source: bool, sink: bool) -> Io;
    fn irq_enabled(&self, enabled: bool);
    fn schedule(&self, ms: u32);
    fn publish(&mut self, cc: Cc, vbus: bool, pd: &Pd) -> Io;
}
pub struct Reply {
    pub objects: Objects,
    pub extended: (u16, u16),
}
/// The caller holds a transaction slot across the exchange. Each port access
/// checks the session under its own lock, which must be released before sleep.
pub trait Transaction {
    fn now(&self) -> u64;
    fn sleep(&mut self, lo: usize, hi: usize);
    fn begin(&mut self, cmd: Command) -> Io;
    fn completion(&mut self, cmd: Command, end: u64) -> Io<Option<Reply>>;
}
pub fn exchange(command: Command, tx: &mut impl Transaction) -> Io<Reply> {
    let idle = tx.now().saturating_add(400);
    loop {
        let result = tx.begin(command);
        if result != Err(BUSY) || tx.now() >= idle {
            result?;
            break;
        }
        tx.sleep(2000, 4000);
    }
    let end = tx
        .now()
        .saturating_add(if matches!(command, Command::Refresh(_)) {
            2000
        } else {
            600
        });
    loop {
        if let Some(reply) = tx.completion(command, end)? {
            return Ok(reply);
        }
        tx.sleep(1500, 2500);
    }
}

pub struct Port<B, P> {
    pub platform: P,
    pub tcpc: Tcpc<B>,
    cc: Cc,
    candidate: Cc,
    debounce: u64,
    try_sink: u64,
    try_source: u64,
    wait_vbus: u64,
    recovery: u64,
    reset_cc: Cc,
    reset_until: u64,
    saw_vbus_off: bool,
    sourcing: u64,
    vbus: bool,
    pub dirty: bool,
    pd: Pd,
}

impl<B: I2cBus + Delay, P: Platform> Port<B, P> {
    pub fn new(tcpc: Tcpc<B>, platform: P, board: Board) -> Self {
        let t = platform.now();
        Self {
            tcpc,
            platform,
            cc: Cc::default(),
            candidate: Cc::default(),
            debounce: 0,
            try_sink: 0,
            try_source: 0,
            wait_vbus: 0,
            recovery: 0,
            reset_cc: Cc::default(),
            reset_until: 0,
            saw_vbus_off: false,
            sourcing: 0,
            dirty: false,
            vbus: false,
            pd: Pd::new(board, Cc::default(), t),
        }
    }
    pub fn publish(&mut self) -> Io {
        self.platform.publish(self.cc, self.vbus, &self.pd)
    }
    pub fn begin(&mut self, command: Command) -> Io {
        let allowed = match command {
            Command::DrSwap(_) => matches!(self.cc.role, Role::Sink | Role::Source),
            _ => self.cc.role == Role::Sink,
        };
        if !allowed || !self.vbus {
            return Err(NODEV);
        }
        // Give pending CC/reset/packet notifications priority over a new AMS.
        if self.tcpc.alerts()? & (0x07 | HARD | FAULT) != 0 {
            return Err(BUSY);
        }
        let action = self.pd.start(command, self.platform.now())?;
        let result = self.apply(action).and_then(|_| self.publish());
        if result.is_err() {
            self.fail()
        }
        self.schedule();
        result
    }
    pub fn completion(&mut self, command: Command, end: u64) -> Io<Option<Reply>> {
        if let Some(status) = self.pd.result.take() {
            if status < 0 {
                return Err(status);
            }
            if matches!(command, Command::Refresh(_)) && (!self.pd.ready() || self.pd.active.pps) {
                return Err(AGAIN);
            }
            return Ok(Some(Reply {
                objects: self.pd.reply,
                extended: self.pd.extended,
            }));
        }
        if self.platform.now() >= end {
            self.fail();
            self.schedule();
            return Err(TIMEOUT);
        }
        Ok(None)
    }
    pub fn revoke(&mut self) {
        self.pd.revoke(self.platform.now());
        self.schedule()
    }
    pub fn schedule(&self) {
        let t = self.platform.now();
        // An active PPS contract needs another Request within 10 s. Source
        // mode also relies on a live TCPC watchdog and software boost checks.
        if self.pd.active.pps || self.cc.role == Role::Source {
            self.platform.wake_for(1600);
        }
        let mut delay = if self.dirty {
            50
        } else if self.cc.role == Role::Source {
            100
        } else if self.cc.role != Role::Open {
            1000
        } else {
            5000
        };
        let policy = if self.vbus { self.pd.next() } else { 0 };
        for deadline in [
            self.debounce,
            self.try_sink,
            self.try_source,
            self.recovery,
            self.sourcing,
            policy,
        ] {
            if deadline != 0 {
                delay = delay.min(deadline.saturating_sub(t));
            }
        }
        self.platform.schedule(delay as u32);
    }
    fn reset_state(&mut self) {
        self.platform.bump();
        self.reset_cc = Cc::default();
        self.cc = Cc::default();
        self.candidate = Cc::default();
        self.debounce = 0;
        self.try_sink = 0;
        self.try_source = 0;
        self.wait_vbus = 0;
        self.sourcing = 0;
        self.vbus = false;
        self.pd = Pd::new(self.pd.board, self.cc, self.platform.now());
    }
    fn detach(&mut self) -> Io {
        self.reset_state();
        let off = self.platform.power(false, false);
        self.tcpc.drp()?;
        self.publish()?;
        off
    }
    pub fn fail(&mut self) {
        // The level IRQ may still be asserted when the adapter stops
        // answering. Let the worker recover it without an interrupt storm.
        if !self.dirty {
            self.platform.irq_enabled(false);
        }
        self.dirty = true;
        self.recovery = self.platform.now().saturating_add(50);
        self.reset_state();
        let _ = self.platform.power(false, false);
        let _ = self.publish();
        self.tcpc.stop(false);
    }
    fn reset(&mut self, transmit: bool) -> Io {
        let cc = self.cc;
        let source = cc.role == Role::Source;
        self.reset_state();
        self.reset_cc = cc;
        if transmit {
            self.tcpc.hard_reset()?;
            self.tcpc.0.delay_us(1500);
        }
        // Source waits tPSHardReset before switching VBUS off, then holds
        // the same CC termination throughout tSrcRecover.
        if source {
            self.tcpc.0.delay_us(26000);
        }
        self.platform.power(false, false)?;
        self.tcpc.reset_power()?;
        self.saw_vbus_off = false;
        self.reset_until = self.platform.now().saturating_add(1500);
        self.recovery = self
            .platform
            .now()
            .saturating_add(if source { 760 } else { 30 });
        self.platform.wake_for(1500);
        self.publish()
    }
    fn recover(&mut self, t: u64) -> Io {
        // A hard reset does not release Rd/Rp. Re-enable SOP reception
        // after vSafe0V and the return of default power on the same pin.
        let mut cc = self.tcpc.cc()?;
        if cc.role != self.reset_cc.role
            || cc.reverse != self.reset_cc.reverse
            || t >= self.reset_until
        {
            self.recovery = 0;
            return self.detach();
        }
        let vbus = self.tcpc.vbus()?;
        self.saw_vbus_off |= !vbus;
        if t < self.recovery {
            return Ok(());
        }
        if cc.role == Role::Sink && (!self.saw_vbus_off || !vbus) {
            self.recovery = t.saturating_add(15);
            return Ok(());
        }
        self.recovery = 0;
        // The inactive CC pin was opened when we attached. Its original
        // Ra reading is needed to restore VCONN for an e-marked cable.
        cc.ra = self.reset_cc.ra;
        self.reset_cc = Cc::default();
        self.tcpc.enable()?;
        self.attach(cc, t)?;
        self.publish()
    }
    fn apply(&mut self, action: Action) -> Io {
        match action {
            Action::None => Ok(()),
            Action::HardReset => self.reset(true),
            Action::Send(message) => {
                self.platform.wake_for(650);
                self.tcpc.send(message)
            }
        }
    }
    fn attach(&mut self, cc: Cc, t: u64) -> Io {
        self.tcpc.attach(cc)?;
        self.cc = cc;
        self.debounce = 0;
        self.try_sink = 0;
        self.try_source = 0;
        self.wait_vbus = 0;
        self.pd = Pd::new(self.pd.board, cc, t);
        self.platform.wake_for(1000);
        match cc.role {
            Role::Source => {
                // Verify the active pin again with fixed Rp before allowing boost.
                let actual = self.tcpc.cc()?;
                if !self.tcpc.safe_zero()?
                    || actual.role != Role::Source
                    || actual.reverse != cc.reverse
                {
                    return self.detach();
                }
                self.platform.power(true, false)?;
                self.sourcing = t.saturating_add(275);
            }
            Role::Sink => {
                self.platform.power(false, true)?;
                self.vbus = true;
                self.tcpc.receive(&self.pd)?;
            }
            _ => self.platform.power(false, false)?,
        }
        Ok(())
    }
    fn sample(&mut self, t: u64) -> Io {
        let cc = self.tcpc.cc()?;
        let vbus = self.tcpc.vbus()?;
        if self.cc.role == Role::Open {
            // connector.try-power-role = "sink". On a DRP source result
            // give the other port one Try.SNK window to become the source.
            if self.try_sink != 0 {
                if t < self.try_sink {
                    return Ok(());
                }
                self.try_sink = 0;
                if cc.role != Role::Sink {
                    self.tcpc.try_role(false)?;
                    self.try_source = t.saturating_add(600);
                    self.debounce = t.saturating_add(15);
                    return Ok(());
                }
            } else if self.try_source != 0 && t >= self.try_source {
                return self.detach();
            } else if cc.role == Role::Source && self.try_source == 0 {
                self.tcpc.try_role(true)?;
                self.try_sink = t.saturating_add(100);
                self.debounce = 0;
                self.candidate = Cc::default();
                self.platform.wake_for(1000);
                return Ok(());
            }
            if self.try_source != 0 && cc.role == Role::Open {
                self.candidate = cc;
                self.debounce = 0;
                return Ok(());
            }
            if cc != self.candidate {
                self.candidate = cc;
                self.wait_vbus = t.saturating_add(650);
                self.debounce = if cc.role == Role::Open {
                    0
                } else {
                    t.saturating_add(110)
                };
                if cc.role == Role::Open {
                    self.tcpc.drp()?;
                } else {
                    self.platform.wake_for(600);
                }
            } else if self.debounce != 0 && t >= self.debounce {
                if (cc.role == Role::Sink && !vbus) || (cc.role == Role::Source && vbus) {
                    if t >= self.wait_vbus {
                        return self.detach();
                    }
                    self.debounce = t.saturating_add(20);
                } else {
                    self.attach(cc, t)?;
                }
            }
            return Ok(());
        }
        if cc.role != self.cc.role || cc.reverse != self.cc.reverse {
            return self.detach();
        }
        self.pd.update_rp(cc.ma);
        match self.cc.role {
            Role::Sink if !vbus => return self.detach(),
            Role::Sink if self.cc.ma != cc.ma => {
                self.cc.ma = cc.ma;
                if self.pd.active.position == 0 {
                    self.pd.active = Contract::typec(cc.ma);
                }
            }
            Role::Source if !vbus => {
                if self.sourcing == 0 || t >= self.sourcing {
                    return self.detach();
                }
            }
            Role::Source if self.sourcing != 0 => {
                self.sourcing = 0;
                self.vbus = true;
                self.tcpc.receive(&self.pd)?;
            }
            _ => {}
        }
        Ok(())
    }

    pub fn poll(&mut self) -> Io {
        let t = self.platform.now();
        if self.recovery != 0 {
            if self.reset_cc.role != Role::Open {
                let bits = self.tcpc.alerts()?;
                self.tcpc.ack(bits)?;
                return self.recover(t);
            }
            if t < self.recovery {
                if self.dirty {
                    return Ok(());
                }
                let bits = self.tcpc.alerts()?;
                return self.tcpc.ack(bits);
            }
            self.recovery = 0;
            if self.dirty {
                self.platform.power(false, false)?;
                self.tcpc.init()?;
                self.tcpc.enable()?;
                self.dirty = false;
                self.platform.irq_enabled(true);
            } else {
                self.tcpc.drp()?;
                self.tcpc.enable()?;
            }
        }
        // Drain the level-low IRQ. Read the FIFO before W1C RX_STATUS.
        for _ in 0..16 {
            let flags = self.tcpc.alerts()?;
            if self.tcpc.faults(flags)? {
                return Err(EIO);
            }
            if flags & HARD != 0 {
                self.tcpc.ack(flags)?;
                return self.reset(false);
            }
            let packet = (flags & RX != 0).then(|| self.tcpc.read_message());
            if flags != 0 {
                self.tcpc.ack(flags)?;
            }
            self.sample(self.platform.now())?;
            if self.vbus {
                let before = (self.pd.host, self.pd.revision);
                let was_source_pd = self.pd.source && self.pd.active.position != 0;
                if flags & TX != 0 {
                    let action = self
                        .pd
                        .transmitted(flags & SUCCESS != 0, self.platform.now());
                    self.apply(action)?;
                }
                if self.recovery != 0 {
                    return Ok(());
                }
                let action = match packet {
                    _ if flags & OVERFLOW != 0 => self.pd.soft_reset(self.platform.now()),
                    Some(Ok(msg)) => self.pd.receive(msg, self.platform.now()),
                    Some(Err(PROTO)) => self.pd.soft_reset(self.platform.now()),
                    Some(Err(err)) => return Err(err),
                    None => Action::None,
                };
                if before != (self.pd.host, self.pd.revision) {
                    self.tcpc.header(&self.pd)?;
                }
                if !was_source_pd && self.pd.source && self.pd.active.position != 0 {
                    self.tcpc.sink_tx_ok(self.pd.revision == 2)?;
                }
                self.apply(action)?;
            }
            if flags == 0 || self.recovery != 0 {
                break;
            }
        }
        if self.vbus {
            let action = self.pd.tick(self.platform.now());
            self.apply(action)?;
        }
        self.publish()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn board() -> Board {
        Board {
            sink: Objects::from(&[0x2601912c, 0x0002d12c, 0xc0dc2164]),
            source: 0x26019096,
            verified_ma: 6200,
            floor_mw: 2500,
        }
    }
    fn caps() -> Objects {
        Objects::from(&[0x2601912c, 0x2d12c, 0xc0c8217c, 0xc0dc217f])
    }
    fn rx(pd: &mut Pd, kind: u16, id: u16, data: Objects) -> Action {
        rx_at(pd, kind, id, data, 100)
    }
    fn rx_at(pd: &mut Pd, kind: u16, id: u16, data: Objects, now: u64) -> Action {
        pd.receive(
            Message {
                header: kind | (id << 9) | 0x180 | (u16::from(data.count) << 12),
                data,
            },
            now,
        )
    }
    fn ready() -> Pd {
        let mut p = Pd::new(board(), decode_cc(0x12, 0x4a), 0);
        let Action::Send(req) = rx(&mut p, 1, 0, caps()) else {
            panic!()
        };
        assert_eq!(req.header, 0x1082);
        assert_eq!(req.data.words[0], 0x2304b12c);
        p.transmitted(true, 100);
        rx(&mut p, 3, 1, Objects::default());
        assert!(!p.ready());
        rx(&mut p, 6, 2, Objects::default());
        assert!(p.ready() && p.connected);
        p
    }

    #[test]
    fn fixed_and_augmented() {
        assert!(board().valid());
        assert_eq!(fixed(0x2601912c), Some((5000, 3000)));
        assert_eq!(fixed(0x2d12c), Some((9000, 3000)));
        assert_eq!(pps(0xc0dc2164), Some((3300, 11000, 5000)));
        assert_eq!(pps(0xd0dc2164), None);
        assert_eq!(board().select_fixed(Objects::from(&[0x2d12c])), Err(PROTO));
        assert_eq!(ready().active.mv, 9000);
    }
    #[test]
    fn authenticated_ranking_and_rdo() {
        let b = board();
        let c = b.select_pps(caps(), true, 9000, 3000).unwrap();
        assert_eq!((c.position, c.hi, c.limit, c.ma), (4, 11000, 6200, 3000));
        assert_eq!(
            b.select_pps(caps(), true, 11000, 6350).unwrap().rdo(2500),
            0x43044c7c
        );
        assert_eq!(
            b.select_pps(caps(), false, 11000, 6350).unwrap().limit,
            5000
        );
        let high = Objects::from(&[0x1912c, 0xc0f0217f]);
        assert_eq!(b.select_pps(high, true, 9000, 6000).unwrap().limit, 5000);
        assert!(b.select_pps(high, true, 12000, 1000).is_err());
    }
    #[test]
    fn refresh_requires_new_fixed_contract() {
        let mut p = ready();
        p.start(Command::Refresh(true), 101).unwrap();
        p.transmitted(true, 102);
        rx(&mut p, 6, 3, Objects::default());
        assert_eq!(p.result, None);
        rx(&mut p, 1, 4, caps());
        p.transmitted(true, 103);
        rx(&mut p, 3, 5, Objects::default());
        assert!(!p.verified);
        rx(&mut p, 6, 6, Objects::default());
        assert!(p.verified);
        assert_eq!(p.result, Some(0));
        p.start(Command::Online(2), 110).unwrap();
        p.transmitted(true, 111);
        rx(&mut p, 3, 7, Objects::default());
        rx(&mut p, 6, 0, Objects::default());
        assert_eq!(p.active.limit, 6200);
        p.discover = false;
        assert_eq!(p.tick(9099), Action::None);
        assert!(matches!(p.tick(9100), Action::Send(_)));
        p.revoke(9101);
        assert!(!p.verified);
    }
    #[test]
    fn reject_wait_timeout() {
        for (kind, status) in [(4, UNSUPPORTED), (12, AGAIN), (16, UNSUPPORTED)] {
            let mut p = ready();
            p.start(Command::Refresh(true), 101).unwrap();
            p.transmitted(true, 102);
            rx(&mut p, kind, 3, Objects::default());
            assert_eq!(p.result, Some(status));
            assert!(!p.verified);
        }
        let mut p = ready();
        p.start(Command::Refresh(true), 101).unwrap();
        p.transmitted(true, 102);
        p.tick(132);
        assert_eq!(p.result, Some(TIMEOUT));
    }
    #[test]
    fn uvdm_transaction() {
        let mut p = ready();
        let obj = Objects::uvdm(0x27170105, &[0x12345678, 2, 3, 4]).unwrap();
        let Action::Send(m) = p.start(Command::Vendor(obj), 101).unwrap() else {
            panic!()
        };
        let mut buf = [0; 31];
        assert_eq!(m.encode(&mut buf), 23);
        assert_eq!(&buf[3..11], &[5, 1, 0x17, 0x27, 0x78, 0x56, 0x34, 0x12]);
        assert_eq!(Message::decode([23, 0, buf[1], buf[2]], &buf[3..23]), Ok(m));
        assert!(Message::decode([23, 1, buf[1], buf[2]], &buf[3..23]).is_err());
        assert!(Objects::uvdm(0x27170105, &[0; 7]).is_err());
        p.transmitted(true, 102);
        for (id, h) in [(3, 0x27170104), (4, 0x27178105), (5, 0x12340105)] {
            rx(&mut p, 15, id, Objects::from(&[h]));
            assert_eq!(p.result, None);
        }
        let response = Objects::from(&[0x27170205, 1, 2, 3, 4]);
        rx(&mut p, 15, 6, response);
        assert_eq!(p.reply, response);
        assert_eq!(p.result, Some(0));
    }
    #[test]
    fn extended_and_resets() {
        let mut p = ready();
        p.start(Command::Extended, 101).unwrap();
        p.transmitted(true, 102);
        rx(&mut p, 0x8001, 3, Objects::from(&[0x27178004, 0x1234]));
        assert_eq!(p.extended, (0x2717, 0x1234));
        p.start(Command::Refresh(true), 103).unwrap();
        rx(&mut p, 13, 0, Objects::default());
        assert_eq!(p.result, Some(RESET));
        assert_eq!(p.tx_id, 0);
        p.transmitted(true, 104);
        assert_eq!(p.tick(600), Action::HardReset);
    }
    #[test]
    fn cc_terminations() {
        for (raw, ma) in [(1, 500), (2, 1500), (3, 3000)] {
            let normal = decode_cc(0x10 | raw, 0x4a);
            assert_eq!(
                (normal.role, normal.reverse, normal.ma),
                (Role::Sink, false, ma)
            );
            assert!(decode_cc(raw << 2, 0x0b).reverse);
        }
        assert_eq!(
            decode_cc(9, 0x4a),
            Cc {
                role: Role::Source,
                reverse: true,
                ra: true,
                ma: 0
            }
        );
        assert_eq!(decode_cc(5, 0x4a).role, Role::Audio);
        assert_eq!(decode_cc(10, 0x4a).role, Role::Debug);
        assert_eq!(decode_cc(0x32, 0x4a).role, Role::Open);
    }
    #[test]
    fn source_contract() {
        let mut p = Pd::new(board(), decode_cc(2, 0x4a), 0);
        assert!(matches!(p.tick(30), Action::Send(_)));
        p.transmitted(true, 31);
        let rdo = Message {
            header: 0x1082,
            data: Objects::from(&[0x13025896]),
        };
        assert!(matches!(p.receive(rdo, 32), Action::Send(_)));
        p.transmitted(true, 33);
        assert!(matches!(p.tick(57), Action::Send(_)));
        p.transmitted(true, 58);
        assert!(p.ready());
        assert_eq!(p.active.ma, 1500);
        assert_eq!(p.start(Command::Refresh(false), 59), Err(AGAIN));
        assert!(matches!(
            p.start(Command::DrSwap(false), 59),
            Ok(Action::Send(_))
        ));
        p.transmitted(true, 60);
        p.receive(
            Message {
                header: 0x283,
                data: Objects::default(),
            },
            61,
        );
        assert!(!p.host && p.source && p.ready());
        assert_eq!(p.result, Some(0));
    }

    #[test]
    fn pps_property_sequence_and_revocation() {
        let mut p = ready();
        p.verified = true;
        for (cmd, mv, ma) in [
            (Command::Online(2), 9000, 3000),
            (Command::Current(6200), 9000, 6200),
            (Command::Voltage(11000), 11000, 6200),
        ] {
            let previous = p.active;
            p.start(cmd, 100).unwrap();
            p.transmitted(true, 100);
            rx(&mut p, 3, 3, Objects::default());
            assert_eq!(p.active, previous);
            rx(&mut p, 6, 4, Objects::default());
            assert_eq!((p.active.mv, p.active.ma), (mv, ma));
        }
        p.revoke(101);
        assert!(matches!(p.tick(101), Action::Send(_)));
        assert_eq!(p.pending.ma, 5000);
        p.transmitted(true, 102);
        rx(&mut p, 3, 5, Objects::default());
        rx(&mut p, 6, 6, Objects::default());
        assert_eq!(p.start(Command::Current(6200), 110), Err(INVALID));
        p.start(Command::Online(1), 110).unwrap();
        assert!(!p.pending.pps);
    }

    #[test]
    fn collision_avoidance_and_duplicate_ids() {
        let mut p = ready();
        p.update_rp(1500);
        assert_eq!(p.start(Command::Refresh(true), 105), Err(BUSY));
        p.update_rp(3000);
        p.start(Command::Refresh(true), 106).unwrap();
        p.transmitted(true, 107);
        assert_eq!(rx(&mut p, 1, 2, caps()), Action::None);
        assert_eq!(p.phase, Phase::Refresh);
        rx(&mut p, 1, 3, caps());
        p.revoke(107);
        p.transmitted(true, 108);
        rx(&mut p, 3, 4, Objects::default());
        rx(&mut p, 6, 5, Objects::default());
        assert!(!p.verified);
    }

    #[test]
    fn identity_svid_discovery_and_dr_swap() {
        let mut p = ready();
        assert!(matches!(p.tick(145), Action::Send(_)));
        p.transmitted(true, 146);
        rx(
            &mut p,
            15,
            3,
            Objects::from(&[0xff00a041, 0x1234, 0, 0x5678abcd]),
        );
        p.transmitted(true, 147);
        rx(&mut p, 15, 4, Objects::from(&[0xff00a042, 0x27170000]));
        assert_eq!(p.identity, (0x2717, 0xabcd));
        rx(&mut p, 9, 5, Objects::default());
        p.transmitted(true, 148);
        assert!(p.host && p.connected && !p.source);
    }

    #[test]
    fn malformed_lengths_and_tx_failure() {
        assert!(Message::decode([31, 0, 0, 0x70], &[0; 27]).is_err());
        assert!(Message::decode([255, 0, 0, 0x70], &[0; 28]).is_err());
        let mut p = ready();
        p.start(Command::Extended, 101).unwrap();
        p.transmitted(true, 102);
        rx(&mut p, 0x8001, 3, Objects::from(&[0x27178018, 0x1234]));
        assert_eq!(p.result, Some(PROTO));
        assert_eq!(p.extended, (0, 0));
        let id = p.tx_id;
        p.start(Command::Refresh(true), 103).unwrap();
        p.transmitted(false, 104);
        assert_eq!(p.tx_id, id);
        assert_eq!(p.result, Some(AGAIN));
    }

    use crate::hw_traits::{HwError, HwResult};
    use crate::mock::{MockDelay, MockI2c};
    use core::cell::Cell;
    use std::{collections::BTreeMap, vec};
    #[derive(Default)]
    struct Chip {
        io: MockI2c,
        delay: MockDelay,
        regs: BTreeMap<u8, u8>,
    }
    impl I2cBus for Chip {
        fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
            assert_eq!(addr, 0x4e);
            let reg = tx[0];
            if self.io.replies.is_empty() {
                self.io.replies.push_back(Ok((0..rx.len())
                    .map(|i| *self.regs.get(&(reg + i as u8)).unwrap_or(&0))
                    .collect()));
            }
            self.io.write_read(addr, tx, rx)?;
            for (i, &v) in tx[1..].iter().enumerate() {
                let byte = self.regs.entry(reg + i as u8).or_default();
                if reg == ALERT {
                    *byte &= !v
                } else {
                    *byte = v
                }
            }
            Ok(())
        }
    }
    impl Delay for Chip {
        fn delay_us(&mut self, us: u32) {
            self.delay.delay_us(us)
        }
    }
    #[derive(Default)]
    struct Host {
        time: Cell<u64>,
        seq: Cell<u32>,
        irq: Cell<bool>,
        power: Cell<(bool, bool)>,
        next: Cell<u32>,
        host: bool,
    }
    impl Platform for Host {
        fn now(&self) -> u64 {
            self.time.get()
        }
        fn bump(&self) {
            self.seq.set(self.seq.get() + 1)
        }
        fn wake_for(&self, _: u32) {}
        fn power(&self, src: bool, snk: bool) -> Io {
            self.power.set((src, snk));
            Ok(())
        }
        fn irq_enabled(&self, on: bool) {
            self.irq.set(on)
        }
        fn schedule(&self, ms: u32) {
            self.next.set(ms)
        }
        fn publish(&mut self, _: Cc, _: bool, pd: &Pd) -> Io {
            self.host = pd.host;
            Ok(())
        }
    }
    type TestPort = Port<Chip, Host>;
    fn port() -> TestPort {
        let mut p = Port::new(Tcpc(Chip::default()), Host::default(), board());
        p.platform.irq.set(true);
        p.tcpc.0.regs.insert(ROLE, 0x5a);
        p
    }
    fn sample(p: &mut TestPort, time: u64, status: u8, vbus: bool) {
        p.platform.time.set(time);
        p.tcpc
            .0
            .regs
            .extend([(0x1d, status), (0x1e, if vbus { 4 } else { 0 })]);
        p.poll().unwrap();
        p.schedule()
    }
    #[test]
    fn initiator_swap_updates_goodcrc_header_and_published_role() {
        let mut p = port();
        p.pd = ready();
        p.cc = decode_cc(0x13, 0x5a);
        assert_eq!(p.begin(Command::DrSwap(true)), Err(NODEV));
        p.vbus = true;
        for (host, id) in [(true, 3), (false, 4)] {
            let cmd = Command::DrSwap(host);
            p.begin(cmd).unwrap();
            assert_eq!(p.tcpc.0.regs[&0x52] & 0x3f, 9 | (u8::from(!host) << 5));
            p.tcpc.0.regs.extend([
                (ALERT, (SUCCESS | RX) as u8),
                (0x30, 3),
                (0x31, 0),
                (0x32, 0x83),
                (0x33, (id << 1) | 1),
            ]);
            sample(&mut p, 110 + u64::from(id), 0x13, true);
            assert_eq!(p.tcpc.0.regs[&0x2e], 4 | (u8::from(host) << 3));
            assert_eq!(p.platform.host, host);
            assert!(p.completion(cmd, 500).unwrap().is_some());
        }
    }

    #[test]
    fn swap_failures_preserve_contract_and_role() {
        let cmd = Command::DrSwap(true);
        let mut p = ready();
        assert_eq!(p.start(Command::DrSwap(false), 101), Ok(Action::None));
        assert_eq!(p.result.take(), Some(0));
        p.update_rp(1500);
        assert_eq!(p.start(cmd, 102), Err(BUSY));
        p.update_rp(3000);
        let contract = p.active;
        for (kind, status) in [
            (4, UNSUPPORTED),
            (12, AGAIN),
            (16, UNSUPPORTED),
            (0, TIMEOUT),
            (1, AGAIN),
        ] {
            p.start(cmd, 103).unwrap();
            assert_eq!(p.start(cmd, 104), Err(BUSY));
            assert_eq!(p.transmitted(kind != 1, 110), Action::None);
            if kind == 0 {
                assert_eq!(p.next(), 140);
                assert_eq!(p.tick(139), Action::None);
                assert_eq!(p.result, None);
                assert_eq!(p.tick(140), Action::None);
            } else if kind != 1 {
                let id = (p.rx_id.unwrap_or(0) + 1) & 7;
                assert_eq!(
                    rx_at(&mut p, kind, id, Objects::default(), 111),
                    Action::None
                );
            }
            assert_eq!(p.result.take(), Some(status));
            assert!(p.ready() && !p.host);
            assert_eq!(p.active, contract);
        }
    }

    #[test]
    fn simultaneous_swap_restarts_protocol() {
        for sent in [false, true] {
            let mut p = ready();
            p.start(Command::DrSwap(true), 101).unwrap();
            if sent {
                p.transmitted(true, 102);
            }
            let Action::Send(m) = rx_at(&mut p, 9, 3, Objects::default(), 103) else {
                panic!()
            };
            assert_eq!(m.header & 31, 13);
            assert_eq!(p.result, Some(RESET));
            assert_eq!(p.phase, Phase::SoftAccept);
            assert!(!p.host);
        }
    }

    #[test]
    fn mi_auth_swap_refresh_and_high_current_pps() {
        let mut p = ready();
        let mut now = 100;
        let mut id = 2;
        let mut step = |p: &mut Pd, command: Option<Command>, kind, data| {
            if let Some(cmd) = command {
                p.start(cmd, now + 1).unwrap();
            }
            if p.busy {
                p.transmitted(true, now + 2);
            }
            now += 3;
            id = (id + 1) & 7;
            rx_at(p, kind, id, data, now);
        };
        let empty = Objects::default();
        step(&mut p, Some(Command::DrSwap(true)), 3, empty);
        assert!(p.host);
        let auth = Objects::uvdm(0x27170105, &[1, 2, 3, 4]).unwrap();
        let reply = Objects::from(&[0x27170205, 5, 6, 7, 8]);
        step(&mut p, Some(Command::Vendor(auth)), 15, reply);
        assert_eq!(p.reply, reply);
        assert_eq!(p.result.take(), Some(0));
        step(&mut p, Some(Command::DrSwap(false)), 3, empty);
        assert!(!p.host && !p.verified);
        step(&mut p, Some(Command::Refresh(true)), 1, caps());
        step(&mut p, None, 3, empty);
        step(&mut p, None, 6, empty);
        assert!(p.verified);
        for cmd in [
            Command::Online(2),
            Command::Voltage(10800),
            Command::Current(6200),
        ] {
            step(&mut p, Some(cmd), 3, empty);
            step(&mut p, None, 6, empty);
            assert_eq!(p.result.take(), Some(0));
        }
        assert!(p.active.pps && !p.host);
        assert_eq!((p.active.mv, p.active.ma), (10800, 6200));
    }

    #[test]
    fn tcpc_probe_mask_and_shutdown() {
        let mut c = Tcpc(Chip::default());
        assert_eq!(c.identify(), Err(NODEV));
        c.0.regs
            .extend([(0, 0xcf), (1, 0x29), (2, 0x60), (3, 0x63)]);
        c.identify().unwrap();
        c.init().unwrap();
        assert_eq!(c.0.regs[&ROLE], 0x5a);
        assert_eq!(c.0.regs[&COMMAND], 0x99);
        assert_eq!(c.0.regs[&MASK], 0);
        c.enable().unwrap();
        assert_eq!(c.0.io.log.last().unwrap().1, [0x12, 0x7f, 0x8e]);
        c.stop(true);
        assert_eq!(c.0.regs[&ROLE], 0x0f);
        assert_eq!(c.0.io.log.last().unwrap().1, [0xbf, 0x84]);
        assert_eq!(c.0.delay.elapsed_us, 83000);
    }
    #[test]
    fn fifo_word_order_and_short_reads() {
        let mut c = Tcpc(Chip::default());
        c.0.io
            .replies
            .extend([Ok(vec![7, 0, 0x81, 0x11]), Ok(vec![0x2c, 0x91, 1, 0x26])]);
        let msg = c.read_message().unwrap();
        assert_eq!(msg.data.words[0], 0x2601912c);
        c.send(msg).unwrap();
        assert_eq!(c.0.io.log[2].1, [0x51, 6, 0x81, 0x11, 0x2c, 0x91, 1, 0x26]);
        assert_eq!(c.0.io.log[3].1, [0x50, 0x20]);
        c.0.io
            .replies
            .extend([Ok(vec![32, 0, 0, 0]), Ok(vec![3, 0]), Err(HwError::Timeout)]);
        assert_eq!(c.read_message(), Err(PROTO));
        assert_eq!(c.read_message(), Err(INVALID));
        assert_eq!(c.alerts(), Err(TIMEOUT));
    }
    #[test]
    fn boot_sink_gets_caps_and_requests_nine_volts() {
        let mut p = Pd::new(board(), decode_cc(0x13, 0x4a), 0);
        assert_eq!(p.tick(464), Action::None);
        let Action::Send(get) = p.tick(465) else {
            panic!()
        };
        assert_eq!(get.header, 0x87);
        assert_eq!(p.transmitted(true, 470), Action::None);
        assert_eq!(p.next(), 500);
        let Action::Send(req) = rx_at(&mut p, 1, 6, caps(), 471) else {
            panic!()
        };
        assert_eq!(req.header, 0x1282);
        assert_eq!(req.data.words[0], 0x2304b12c);
        p.transmitted(true, 475);
        assert_eq!(rx_at(&mut p, 3, 7, Objects::default(), 476), Action::None);
        assert_eq!(rx_at(&mut p, 6, 0, Objects::default(), 500), Action::None);
        assert!(p.ready());
        assert_eq!((p.active.mv, p.active.ma), (9000, 3000));
    }

    #[test]
    fn boot_sink_stale_id_resets_once_after_goodcrc() {
        let mut p = Pd::new(board(), decode_cc(0x13, 0x4a), 0);
        p.tick(465);
        p.transmitted(true, 470);
        assert_eq!(p.tick(499), Action::None);
        let Action::Send(reset) = p.tick(500) else {
            panic!()
        };
        assert_eq!(reset.header, 0x8d);
        p.transmitted(true, 501);
        rx_at(&mut p, 3, 0, Objects::default(), 502);
        assert_eq!(p.phase, Phase::ResetCaps);
        assert_eq!(p.tick(p.next()), Action::None);
        assert_eq!(p.next(), u64::MAX);
        let Action::Send(req) = rx_at(&mut p, 1, 1, caps(), 970) else {
            panic!()
        };
        assert_eq!(req.header, 0x1282);
    }

    #[test]
    fn boot_partner_soft_reset_restarts_both_message_ids() {
        let mut p = Pd::new(board(), decode_cc(0x13, 0x4a), 0);
        p.tick(465);
        p.transmitted(true, 466);
        let Action::Send(accept) = rx_at(&mut p, 13, 0, Objects::default(), 467) else {
            panic!()
        };
        assert_eq!(accept.header, 0x83);
        assert_eq!(p.transmitted(true, 468), Action::None);
        let Action::Send(req) = rx_at(&mut p, 1, 1, caps(), 469) else {
            panic!()
        };
        assert_eq!(req.header, 0x1282);
        assert_eq!(p.transmitted(true, 470), Action::None);
        assert_eq!(rx_at(&mut p, 3, 2, Objects::default(), 471), Action::None);
        assert_eq!(rx_at(&mut p, 6, 3, Objects::default(), 500), Action::None);
        assert!(p.ready());
    }

    #[test]
    fn boot_typec_probe_failure_never_cycles_vbus() {
        for alert in [0, 0x10, 0x20] {
            let mut p = port();
            sample(&mut p, 1, 0x13, true);
            sample(&mut p, 111, 0x13, true);
            sample(&mut p, 576, 0x13, true);
            assert_eq!(p.pd.phase, Phase::ProbeCaps);
            p.tcpc.0.regs.insert(ALERT, alert);
            sample(&mut p, 606, 0x13, true);
            sample(&mut p, 5000, 0x13, true);
            assert_eq!(p.pd.active, Contract::typec(3000));
            assert_eq!(p.pd.tx_id, 0);
            assert_eq!(p.pd.next(), u64::MAX);
            assert_eq!(p.tcpc.0.regs[&TRANSMIT], 2 << 4);
            assert_eq!(p.platform.power.get(), (false, true));
            assert_eq!(p.platform.seq.get(), 0);
            assert!(p.vbus && p.recovery == 0);
        }
    }

    #[test]
    fn fresh_caps_bypass_probe() {
        let p = ready();
        assert_eq!(p.tx_id, 1);
        assert_eq!((p.active.mv, p.active.ma), (9000, 3000));
    }

    #[test]
    fn debounce_restarts_on_rp_change_and_waits_for_vbus() {
        let mut p = port();
        sample(&mut p, 1, 0x11, false);
        assert_eq!(p.platform.next.get(), 110);
        sample(&mut p, 100, 0x12, false);
        sample(&mut p, 209, 0x12, false);
        assert_eq!(p.cc.role, Role::Open);
        sample(&mut p, 210, 0x12, false);
        assert_eq!(p.platform.next.get(), 20);
        sample(&mut p, 230, 0x12, true);
        assert_eq!(p.platform.power.get(), (false, true));
        assert_eq!(p.cc.ma, 1500);
        sample(&mut p, 231, 0x13, true);
        assert_eq!(p.pd.active.ma, 3000);
        sample(&mut p, 232, 0x13, false);
        assert_eq!(p.platform.seq.get(), 1);
        assert_eq!(p.platform.power.get(), (false, false));
        assert_eq!(p.cc.role, Role::Open);
    }
    #[test]
    fn try_sink_prefers_partner_rp() {
        let mut p = port();
        sample(&mut p, 0, 2, false);
        assert_eq!(p.platform.next.get(), 100);
        assert_eq!(p.tcpc.0.regs[&ROLE], 10);
        sample(&mut p, 99, 8, true);
        assert_eq!(p.debounce, 0);
        sample(&mut p, 100, 8, true);
        sample(&mut p, 210, 8, true);
        assert!(p.cc.reverse);
        assert_eq!(p.cc.role, Role::Sink);
    }
    #[test]
    fn try_source_requires_safe_zero_and_live_boost() {
        for safe in [false, true] {
            let mut p = port();
            p.tcpc.0.regs.insert(0x9b, if safe { 2 } else { 0 });
            for t in [0, 100, 115, 225] {
                sample(&mut p, t, if t == 100 { 0 } else { 2 }, false)
            }
            assert_eq!(p.platform.power.get(), (safe, false));
            if safe {
                assert_eq!(p.cc.role, Role::Source);
                assert!(!p.vbus);
                sample(&mut p, 500, 2, false);
                assert_eq!(p.platform.power.get(), (false, false));
            }
            assert_eq!(p.cc.role, Role::Open);
        }
    }
    #[test]
    fn try_source_and_missing_vbus_expire() {
        let mut p = port();
        for t in [0, 100, 699, 700] {
            sample(&mut p, t, if t == 0 { 2 } else { 0 }, false)
        }
        assert_eq!(p.platform.seq.get(), 1);
        sample(&mut p, 701, 0x11, false);
        sample(&mut p, 1351, 0x11, false);
        assert_eq!(p.platform.seq.get(), 2);
        assert_eq!(p.tcpc.0.regs[&ROLE], 0x5a);
    }
    #[test]
    fn hard_reset_requires_vbus_cycle_on_same_pin() {
        let mut p = port();
        sample(&mut p, 0, 0x12, true);
        sample(&mut p, 110, 0x12, true);
        p.tcpc.0.regs.insert(ALERT, HARD as u8);
        sample(&mut p, 111, 0x12, true);
        assert_eq!(p.platform.seq.get(), 1);
        sample(&mut p, 141, 0x12, true);
        assert!(!p.vbus);
        sample(&mut p, 150, 0x12, false);
        sample(&mut p, 156, 0x12, true);
        assert!(p.vbus);
        assert_eq!(p.cc.role, Role::Sink);
    }
    #[test]
    fn fault_masks_irq_until_worker_reinitializes() {
        let mut p = port();
        p.tcpc.0.regs.extend([(ALERT + 1, 2), (0x1f, 1)]);
        assert_eq!(p.poll(), Err(EIO));
        p.fail();
        assert!(p.dirty && !p.platform.irq.get());
        let count = p.tcpc.0.io.log.len();
        sample(&mut p, 49, 0, false);
        assert_eq!(p.tcpc.0.io.log.len(), count);
        sample(&mut p, 50, 0, false);
        assert!(!p.dirty && p.platform.irq.get());
    }
    #[test]
    fn transaction_yields_to_pending_alert_and_times_out() {
        let mut p = port();
        p.pd = ready();
        p.cc = decode_cc(0x12, 0x5a);
        p.vbus = true;
        p.tcpc.0.regs.insert(ALERT, RX as u8);
        assert_eq!(p.begin(Command::Extended), Err(BUSY));
        p.tcpc.0.regs.insert(ALERT, 0);
        p.begin(Command::Extended).unwrap();
        assert!(p.completion(Command::Extended, 10).unwrap().is_none());
        p.platform.time.set(10);
        assert!(matches!(p.completion(Command::Extended, 10), Err(TIMEOUT)));
        assert!(p.dirty);
    }

    #[test]
    fn pd_exchange_deadlines() {
        struct Fault(bool);
        impl Transaction for Fault {
            fn now(&self) -> u64 {
                0
            }
            fn sleep(&mut self, _: usize, _: usize) {
                panic!("transport error must stop exchange")
            }
            fn begin(&mut self, _: Command) -> Io {
                if self.0 {
                    Err(-5)
                } else {
                    Ok(())
                }
            }
            fn completion(&mut self, _: Command, end: u64) -> Io<Option<Reply>> {
                assert_eq!(end, 600);
                Err(-121)
            }
        }
        for early in [true, false] {
            assert_eq!(
                exchange(Command::DrSwap(true), &mut Fault(early)).err(),
                Some(if early { -5 } else { -121 })
            );
        }
    }

    #[test]
    fn exchange_bounds_contention_and_refresh_wait() {
        #[derive(Default)]
        struct Tx {
            clock: MockDelay,
            busy: u64,
            end: u64,
        }
        impl Transaction for Tx {
            fn now(&self) -> u64 {
                self.clock.elapsed_us / 1000
            }
            fn sleep(&mut self, lo: usize, _: usize) {
                self.clock.delay_us(lo as u32)
            }
            fn begin(&mut self, _: Command) -> Io {
                if self.now() < self.busy {
                    Err(BUSY)
                } else {
                    Ok(())
                }
            }
            fn completion(&mut self, _: Command, end: u64) -> Io<Option<Reply>> {
                self.end = end;
                if self.now() >= end {
                    Err(TIMEOUT)
                } else {
                    Ok(None)
                }
            }
        }
        let mut tx = Tx {
            busy: 401,
            ..Default::default()
        };
        assert!(matches!(exchange(Command::Extended, &mut tx), Err(BUSY)));
        assert_eq!(tx.now(), 400);
        assert!(matches!(exchange(Command::Extended, &mut tx), Err(TIMEOUT)));
        assert_eq!(tx.end, 1002);
        assert!(matches!(
            exchange(Command::Refresh(true), &mut tx),
            Err(TIMEOUT)
        ));
        assert_eq!(tx.end, 3002);
    }
}
