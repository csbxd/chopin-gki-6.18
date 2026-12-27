// SPDX-License-Identifier: GPL-2.0-only
//! MT6885 mailbox pins use 64-bit slots. Pool TX occupies 34 words,
//! RX occupies the last 30 words, starting at pin 17.
use super::*;
use hw_traits::{HwError, HwResult, Regmap};
use kmi::regmap::{regmap_read, regmap_update_bits_base, regmap_write};

use wire::{le32, put, Packet, LOGGER_TX};

pub(super) struct Syscon(pub(super) *mut b::regmap);
impl Regmap for Syscon {
    fn read(&mut self, reg: u32) -> HwResult<u32> {
        let mut v = 0;
        check(unsafe { regmap_read(self.0, reg, &mut v) }).map_err(HwError::Errno)?;
        Ok(v)
    }
    fn write(&mut self, reg: u32, value: u32) -> HwResult {
        check(unsafe { regmap_write(self.0, reg, value) }).map_err(HwError::Errno)
    }
    fn update_bits(&mut self, reg: u32, mask: u32, value: u32) -> HwResult {
        check(unsafe {
            regmap_update_bits_base(self.0, reg, mask, value, null_mut(), false, false)
        })
        .map_err(HwError::Errno)
    }
}

pub(super) struct Stats {
    pub seen: [u32; 4],
    pub ids: u32,
    pub actions: u32,
    pub packets: u32,
    pub tx: u32,
    pub ack: u32,
    pub messages: u32,
    pub malformed: u32,
    pub busy: u32,
    pub notify: u32,
    pub commands: u32,
    pub errors: u32,
    pub timeouts: u32,
    pub rejected: u32,
    pub late: u32,
    pub retries: u32,
    pub recovered: u32,
    pub wake_errors: u32,
    pub lock: i32,
    pub unlock: i32,
    pub logger_bytes: u32,
    samples: u32,
    seen_samples: u32,
    backwards: u32,
    min_us: u32,
    max_us: u32,
    xyz: [i64; 3],
    off: bool,
}

impl Mailbox {
    fn idle(self, mask: u32, ms: i64) -> Res {
        let end = deadline(ms);
        while self.tx.read(0) & mask != 0 {
            if expired(end) {
                return Err(ETIMEDOUT);
            }
            sleep(50, 100);
        }
        Ok(())
    }
    pub(super) fn send(mut self, pin: u32, data: &[u8]) -> Res {
        let (_, mask) = wire::tx_slot(pin, data.len()).map_err(|e| e.to_errno())?;
        self.idle(mask, 20).map_err(|_| EBUSY)?;
        wire::transmit(&mut self.base, &mut self.tx, pin, data, || unsafe {
            b::wmb()
        })
        .map_err(|e| e.to_errno())
    }
}

impl State {
    pub(super) fn wake(&mut self, enable: bool) -> Res {
        let end = deadline(50);
        let result = wire::request_awake(&mut Syscon(self.infra), &mut self.awake, enable, || {
            if expired(end) {
                return false;
            }
            sleep(15, 30);
            true
        })
        .map_err(|e| e.to_errno());
        if enable {
            self.stats.lock = errno(result);
        } else {
            self.stats.unlock = errno(result);
        }
        if result.is_err() {
            self.stats.wake_errors = self.stats.wake_errors.saturating_add(1);
            if self.started {
                if enable {
                    self.cfg.write(0x98, 1 << 16);
                }
                self.request_reset();
            }
        }
        result
    }

    pub(super) fn release_awake(&mut self, result: Res) -> Res {
        if self.awake {
            result.and(self.wake(false))
        } else {
            result
        }
    }

    pub(super) fn transaction(&mut self, f: impl FnOnce(&mut Self) -> Res) -> Res {
        if !self.started || self.reset || self.faults != 0 {
            return Err(ENODEV);
        }
        let result = self.wake(true).and_then(|()| f(self));
        self.release_awake(result)
    }

    fn pool_send(&mut self, mb: Mailbox, id: u32, data: &[u8]) -> Res {
        if !self.ready() {
            return Err(EAGAIN);
        }
        let frame = wire::pool_frame(id, data).ok_or(EINVAL)?;
        let ret = mb.send(0, &frame);
        if ret.is_ok() {
            self.stats.tx = self.stats.tx.wrapping_add(1);
        } else {
            self.stats.busy = self.stats.busy.saturating_add(1);
        }
        ret
    }

    pub(super) fn audio_send(&mut self, id: u32, data: &[u8]) -> Res {
        if !self.audio_ready() {
            return Err(EAGAIN);
        }
        self.transaction(|s| {
            if id == 4 {
                s.pool_send(s.m2, 4, data)?;
                s.m2.idle(1, 20)
            } else {
                s.m1.send(4, data)?;
                s.m1.idle(1 << 4, 20)
            }
        })
    }

    pub(super) fn reply_logger(&mut self) -> Res {
        let msg = wire::logger_frame();
        self.m3.send(3, &msg)?;
        self.logger_sent = true;
        self.m3.idle(LOGGER_TX, 50)?;
        self.logger.write(8, 1);
        Ok(())
    }

    fn pool_receive(&mut self, mut mb: Mailbox, core0: bool) -> Packet {
        let mut bytes = [0; 112];
        let Ok(Some((id, len))) = wire::receive_pool(&mut mb.base, &mut mb.rx, &mut bytes) else {
            self.stats.malformed = self.stats.malformed.saturating_add(1);
            return Packet::Ignore;
        };
        self.stats.packets = self.stats.packets.wrapping_add(1);
        self.stats.ids |= 1 << id;
        let Some(data) = bytes.get(..len) else {
            return Packet::Ignore;
        };
        if id == 3 && len >= 4 && bytes[1] < 32 {
            self.stats.actions |= 1 << bytes[1];
        }
        let packet = wire::classify(id, core0, self.ready(), data);
        match packet {
            Packet::Audio => api::notify_elliptic(len, bytes.as_mut_ptr()),
            Packet::Init => {
                self.stats.notify = self.stats.notify.wrapping_add(1);
                if self.started {
                    self.request_reset();
                }
                self.initialized = true;
            }
            Packet::Notice(wp) => {
                self.stats.notify = self.stats.notify.wrapping_add(1);
                if self.configured && !self.reset {
                    if self.sensors {
                        self.drain(&bytes, len);
                    } else if let Some(wp) = wp {
                        self.hf.packet_wp = wp;
                    }
                }
            }
            Packet::Response => {
                self.response_len = len.min(48);
                put(&mut self.response, &bytes);
                if bytes[1] == 4 && bytes[2] == 0 {
                    self.configured = true;
                }
                if bytes[1] == 5 && bytes[2] == 0 && len >= 24 && le32(&bytes[4..]) == 12 {
                    self.hf.identity(&bytes);
                }
            }
            Packet::Chre(reply) => {
                // CHREX re-arms gRxBuf. Keep the wake vote until the ISR
                // consumes it, including late replies outside a transaction.
                let acquire = !self.awake;
                let result = if acquire { self.wake(true) } else { Ok(()) }
                    .and_then(|()| self.pool_send(mb, 2, &(len as u32).to_le_bytes()))
                    .and_then(|()| mb.idle(1, 20));
                if acquire {
                    let _ = self.release_awake(result);
                }
                if result.is_ok() {
                    self.stats.ack = self.stats.ack.wrapping_add(1);
                }
                if let Some(reply) = reply {
                    self.stats.messages = self.stats.messages.wrapping_add(1);
                    self.reply = reply;
                } else {
                    self.stats.malformed = self.stats.malformed.saturating_add(1);
                }
            }
            Packet::Ignore => {}
        }
        packet
    }

    pub(super) fn receive(&mut self) {
        let pins = [
            self.m1.rx.read(0),
            self.m2.rx.read(0),
            self.m3.rx.read(0),
            self.m4.rx.read(0),
        ];
        for (seen, mask) in self.stats.seen.iter_mut().zip(pins) {
            *seen |= mask;
        }
        let [a, b, c, d] = pins;
        if a & wire::SLEEP_ACK != 0 {
            self.m1.rx.write(0, wire::SLEEP_ACK);
        }
        for (i, (mut mb, status)) in [(self.m1, a), (self.m3, c)].into_iter().enumerate() {
            if let Ok((size, logger)) = wire::receive_boot(&mut mb.base, &mut mb.rx, i == 1, status)
            {
                if let Some(size) = size {
                    self.ready[i] = size;
                }
                self.logger_init |= logger;
            }
        }
        // Both cores share the reply slots. Let the waiter inspect a reply
        // before consuming another packet from either mailbox.
        for (mb, status, core0) in [(self.m2, b, true), (self.m4, d, false)] {
            if wire::drain_pool(status, || mb.rx.read(0), || self.pool_receive(mb, core0)) {
                break;
            }
        }
        if wire::pending(pins) {
            let _ = wire::clear_spm(&mut self.cfg);
        }
    }

    fn service(&mut self, ms: i64, done: impl Fn(&Self) -> bool) -> bool {
        let end = deadline(ms);
        loop {
            self.receive();
            if done(self) {
                return true;
            }
            if expired(end) {
                return false;
            }
            sleep(350, 650);
        }
    }

    pub(super) fn query(&mut self, sensor: u8, action: u8, param: u32) -> Res {
        self.receive();
        self.response_len = 0;
        let (now, ticks) = if action == 8 {
            unsafe { (scp_boottime(), scp_counter()) }
        } else {
            (0, 0)
        };
        let req = wire::query(sensor, action, param, now, ticks);
        self.pool_send(self.m2, 3, &req)?;
        let end = deadline(if action == 10 {
            250
        } else if self.sensors {
            150
        } else {
            90
        });
        loop {
            self.receive();
            if self.response_len >= 4 && self.response[0] == sensor && self.response[1] == action {
                if self.response[2] != 0 {
                    return Err(EREMOTEIO);
                }
                return Ok(());
            }
            if expired(end) {
                break;
            }
            sleep(350, 650);
        }
        // Match the probe's observation window for optional identities
        // and timestamp posts. Discovery checks the required IMU separately.
        if matches!(action, 5 | 8) {
            Ok(())
        } else {
            Err(ETIMEDOUT)
        }
    }

    fn exchange(&mut self, msg: &[u8], reason: u32, attempts: u8) -> Res {
        self.stats.commands = self.stats.commands.wrapping_add(1);
        let ret = self.transaction(|s| {
            s.receive();
            let mut prior = s.stats.messages;
            let mut err = ETIMEDOUT;
            let late = deadline(200);
            // Firmware deduplicates identical sequences, including flush.
            for attempt in 0..attempts {
                if attempt != 0 {
                    if s.service(10, |s| {
                        prior != s.stats.messages
                            && s.reply.seq == s.seq
                            && s.reply.accepted(reason)
                    }) {
                        if expired(late) {
                            s.stats.late = s.stats.late.saturating_add(1);
                        }
                        s.stats.recovered = s.stats.recovered.saturating_add(1);
                        return Ok(());
                    }
                    s.stats.retries = s.stats.retries.saturating_add(1);
                }
                if s.reset {
                    return Err(EAGAIN);
                }
                if let Err(e) = s.pool_send(s.m2, 1, msg) {
                    err = e;
                    continue;
                }
                let end = deadline(100);
                loop {
                    s.receive();
                    if prior != s.stats.messages && s.reply.seq == s.seq {
                        prior = s.stats.messages;
                        match s.reply.disposition(reason) {
                            wire::Disposition::Wait => {}
                            wire::Disposition::Busy => {
                                sleep(10_000, 15_000);
                                err = EBUSY;
                                break;
                            }
                            wire::Disposition::Done => {
                                if expired(late) {
                                    s.stats.late = s.stats.late.saturating_add(1);
                                }
                                if attempt != 0 {
                                    s.stats.recovered = s.stats.recovered.saturating_add(1);
                                }
                                return Ok(());
                            }
                            wire::Disposition::Reject => {
                                s.stats.rejected = s.stats.rejected.saturating_add(1);
                                err = EREMOTEIO;
                                break;
                            }
                        }
                    }
                    if expired(end) {
                        s.stats.timeouts = s.stats.timeouts.saturating_add(1);
                        err = ETIMEDOUT;
                        break;
                    }
                    sleep(120, 230);
                }
                prior = s.stats.messages;
            }
            Err(err)
        });
        if ret.is_err() {
            self.stats.errors = self.stats.errors.saturating_add(1);
        }
        ret
    }

    pub(super) fn command(
        &mut self,
        ty: u8,
        mode: u8,
        rate: u32,
        latency: u64,
        extra: &[u8],
    ) -> Res {
        let mut msg = [0; 82];
        self.seq = self.seq.wrapping_add(1);
        let len = wire::config(&mut msg, self.seq, ty, mode, rate, latency, extra).ok_or(EINVAL)?;
        self.exchange(msg.get(..len).ok_or(EINVAL)?, wire::WRITE_EVENT, 5)
    }
    pub(super) fn mask(&mut self, mask: bool) -> Res {
        let reason = if mask { wire::MASK } else { wire::UNMASK };
        self.seq = self.seq.wrapping_add(1);
        let ret = self.exchange(&wire::interrupt(self.seq, reason), reason, 3);
        self.hf.mask_result(mask, ret.is_ok());
        ret
    }

    fn measure(&mut self) -> Res {
        if self.sensors || self.owned {
            return Err(EBUSY);
        }
        self.start()?;
        self.command(1, 0, 102400, 0, &[])?;
        let on = self.command(1, 1, 102400, 0, &[]);
        if on.is_ok() {
            self.service(1200, |_| false);
        }
        let off = self.command(1, 0, 102400, 0, &[]);
        self.stats.off = off.is_ok();
        on.and(off)?;
        let mut rp = self.fifo.read(0);
        let mut wp = self.fifo.read(4);
        if wp == 0 {
            wp = self.hf.packet_wp;
        }
        if !wire::fifo_valid(rp, wp, self.fifo.read(8)) {
            return Err(-(b::EPROTO as i32));
        }
        let mut prev = 0;
        let st = &mut self.stats;
        while rp != wp && st.seen_samples < 512 {
            let rec = self.fifo.at(wire::HEADER as usize).at(rp as usize);
            rp = wire::next_record(rp);
            st.seen_samples += 1;
            let ts = rec.stamp();
            if rec.read(0) & 0xffff != 0 || ts == 0 {
                continue;
            }
            if ts <= prev {
                st.backwards = st.backwards.saturating_add(1);
            } else if prev != 0 {
                let us = ((ts - prev) / 1000).min(u32::MAX as u64) as u32;
                if st.min_us == 0 || us < st.min_us {
                    st.min_us = us;
                }
                st.max_us = st.max_us.max(us);
            }
            prev = ts;
            for (i, sum) in st.xyz.iter_mut().enumerate() {
                *sum = sum.saturating_add(rec.read(12 + i * 4) as i32 as i64);
            }
            st.samples = st.samples.saturating_add(1);
        }
        self.fifo.write(0, rp);
        if st.samples < 10 || st.backwards != 0 || rp != wp {
            Err(-(b::ENODATA as i32))
        } else {
            Ok(())
        }
    }
}

pub(super) fn scp_measure() -> i32 {
    errno(with_state(|s| {
        let r = s.measure();
        s.last = errno(r);
        r
    }))
}

pub(super) unsafe fn scp_show(buf: *mut c_char, which: u32) -> isize {
    with_state(|s| Ok(unsafe { diagnostics(s, buf, which) })).unwrap_or_else(|e| e) as isize
}

unsafe fn diagnostics(s: &State, buf: *mut c_char, which: u32) -> i32 {
    let mut n = 0i32;
    macro_rules! emit {
        ($fmt:expr, $($arg:expr),+ $(,)?) => {
            n = n.saturating_add(unsafe { sysfs_emit_at(buf, n, $fmt.as_ptr(), $($arg),+) })
        };
    }
    let st = &s.stats;
    let h = &s.hf;
    if kmi::profile::LAB && which == 2 {
        emit!(c"image_reserved=%u share_reserved=%u\n", 1u32, 1u32);
        emit!(
            c"mux=%x enable=%x safe=%x pd0=%x pd1=%x l1=%x tail=%x\n",
            s.clk.read(0),
            s.clk.read(4),
            s.clk.read(8),
            s.clk.read(0x80),
            s.clk.read(0x84),
            s.clk.read(0x2c),
            s.clk.read(0x94)
        );
        let pc = [s.core0.read(0x80), s.core1.read(0x80)];
        sleep(2800, 3400);
        emit!(
            c"reset=%x,%x status=%x,%x pc_changed=%u,%u reboot=%x\n",
            s.core0.read(0),
            s.core1.read(0),
            s.core0.read(0x70),
            s.core1.read(0x70),
            (pc[0] != s.core0.read(0x80)) as u32,
            (pc[1] != s.core1.read(0x80)) as u32,
            s.core0.read(0x54)
        );
        emit!(
            c"shared_window=%u size=%x\n",
            (s.core0.read(0x44) == SHARED) as u32,
            s.core0.read(0x48)
        );
        if s.clk.read(0x80) & 1 == 0 && !s.owned {
            emit!(
                c"loader=%x/%x firmware=%x/%x pool=%x/%x backup=%x abi=%x\n",
                s.tcm.read(4),
                s.tcm.read(8),
                s.tcm.read(12),
                s.tcm.read(16),
                s.tcm.read(20),
                s.tcm.read(24),
                s.tcm.read(28),
                s.tcm.read(32)
            );
        }
    } else if which == 0 {
        emit!(c"attempted=%u owned=%u result=%d ready=%u ready_size=%x init=%u config=%u info=%u resets=%u\n",(s.owned||s.last!=0) as u32,s.owned as u32,s.last,s.ready() as u32,s.ready[0],s.initialized as u32,s.configured as u32,h.present&1,s.resets);
        emit!(
            c"clk_mux=%x freq=%u/%u vol=%x dvfs=%u\n",
            s.clk.read(0),
            s.core0.read(0x50),
            s.core0.read(0x4c),
            s.cfg.read(0x20),
            s.dvfs_ready as u32
        );
        // seen[] is a lifetime OR and busy counts failed sends.
        emit!(
            c"mbox2_rx_now=%x mbox2_tx_now=%x reset_pending=%u wdt_irq=%x,%x status=%x,%x reboot=%x,%x\n",
            s.m2.rx.read(0), s.m2.tx.read(0), s.reset as u32,
            s.core0.read(0x30), s.core1.read(0x30),
            s.core0.read(0x70), s.core1.read(0x70),
            s.core0.read(0x54), s.core1.read(0x54)
        );
        emit!(
            c"mbox3=%x mbox4=%x ready1_size=%x\n",
            st.seen[2],
            st.seen[3],
            s.ready[1]
        );
        emit!(
            c"spm=%u lock=%d unlock=%d held=%u logger=%u reply=%u position=%u\n",
            s.ready() as u32,
            st.lock,
            st.unlock,
            s.awake as u32,
            s.logger_init as u32,
            s.logger_sent as u32,
            st.logger_bytes
        );
        emit!(c"mbox1=%x mbox2=%x ids=%x actions=%x rx=%u tx=%u notify=%u ack=%u crc_ok=%u invalid=%u busy=%u\n",st.seen[0],st.seen[1],st.ids,st.actions,st.packets,st.tx,st.notify,st.ack,st.messages,st.malformed,st.busy);
        emit!(
            c"seen=%u accel=%u bad_fifo=%u backwards=%u min_us=%u max_us=%u stop_tx=%u\n",
            st.seen_samples,
            st.samples,
            h.bad_fifo,
            st.backwards.saturating_add(h.backwards),
            st.min_us,
            st.max_us,
            st.off as u32
        );
        if st.samples != 0 {
            for (i, &sum) in st.xyz.iter().enumerate() {
                emit!(
                    c"mean_%c=%lld\n",
                    120 + i as i32,
                    sum.checked_div(st.samples as i64).unwrap_or(0)
                );
            }
        }
    } else {
        emit!(c"started=%u readers=%u found=%x present=%x commands=%u errors=%u irq_faults=%u dropped=%u bad_time=%u synced=%u\n",s.started as u32,s.users(),h.found,h.present,st.commands,st.errors,s.faults,h.dropped,h.bad_event,h.synced as u32);
        emit!(
            c"screen_off=%u suspended=%u masked=%u mask_dirty=%u dirty=%x\n",
            h.screen_off as u32,
            h.suspended as u32,
            h.masked as u32,
            h.mask_dirty as u32,
            h.dirty
        );
        emit!(
            c"seq=%u reply=%u reason=%x length=%u status=%u\n",
            s.seq,
            s.reply.seq,
            s.reply.reason,
            s.reply.bytes as u32,
            s.reply.status as u32
        );
        emit!(c"zero_data=%u untimed_aux=%u\n", h.zero_data, h.untimed_aux);
        emit!(c"events=%x bytes=%u header_wp=%u packet_wp=%u records=%u anchors=%u counter_syncs=%u\n",h.notices,h.length,h.header_wp,h.packet_wp,h.records,h.anchors,h.syncs);
        emit!(
            c"timeouts=%u late=%u rejected=%u retries=%u recovered=%u wake_errors=%u\n",
            st.timeouts,
            st.late,
            st.rejected,
            st.retries,
            st.recovered,
            st.wake_errors
        );
        for (i, ty) in wire::types().enumerate() {
            let sensor = &h.streams[i & 31];
            emit!(
                c"type=%u supported=%u rate=%u received=%llu latency_ns=%llu\n",
                ty as u32,
                (h.present >> i) & 1,
                sensor.rate,
                sensor.received,
                sensor.latency
            );
        }
    }
    n
}
