// SPDX-License-Identifier: GPL-2.0-only
#![forbid(unsafe_code)]

//! MT6893 AP channel, APDMA v1 and independent CCU trigger window.
use crate::hw_traits::{Delay, HwError, HwResult, Mmio};
const DATA: usize = 0x00;
const TARGET: usize = 0x04;
const IRQ_MASK: usize = 0x08;
const STATUS: usize = 0x0c;
const CONTROL: usize = 0x10;
const LEN: usize = 0x14;
const COUNT: usize = 0x18;
const DELAY: usize = 0x1c;
const TIMING: usize = 0x20;
const START: usize = 0x24;
const EXT: usize = 0x28;
const LTIMING: usize = 0x2c;
const HS: usize = 0x30;
const IO_CFG: usize = 0x34;
const FIFO_CLR: usize = 0x38;
const MCU_INTR: usize = 0x40;
const AUX_LEN: usize = 0x44;
const DIVIDER: usize = 0x48;
const COMPLETE: u16 = 1;
const XFER_ERR: u16 = (1 << 8) | (1 << 5) | (1 << 3) | (1 << 2) | (1 << 1);
const CTRL_WRITE: u16 = (1 << 5) | (1 << 3);
const CTRL_WRRD: u16 = CTRL_WRITE | (1 << 4) | (1 << 1);
const CTRL_DMA: u16 = (1 << 2) | (1 << 8) | (1 << 9);
const FIFO_SIZE: usize = 8;
const RD: u16 = 1;
const DMA_SAFE: u16 = 0x0200;
const STOP: u16 = 0x8000;

const DMA_INT_FLAG: usize = 0;
const DMA_EN: usize = 0x08;
const DMA_RST: usize = 0x0c;
const DMA_CON: usize = 0x18;
const DMA_TX: usize = 0x1c;
const DMA_RX: usize = 0x20;
const DMA_TX_LEN: usize = 0x24;
const DMA_RX_LEN: usize = 0x28;
const DMA_TX_HIGH: usize = 0x54;
const DMA_RX_HIGH: usize = 0x58;
const DMA_ASYNC_SKIP: u32 = (1 << 2) | (1 << 4);
const DMA_DIR_CHANGE: u32 = 1 << 9;
/// Addressable bits for coherent APDMA transfers.
pub const DMA_MASK: u64 = (1 << 36) - 1;

/// Minimum mapping per AP or CCU channel.
pub const WINDOW_SIZE: u32 = DIVIDER as u32 + 2;
/// Minimum APDMA mapping.
pub const DMA_SIZE: u32 = DMA_RX_HIGH as u32 + 4;
#[derive(Clone, Copy)]
/// Divider and resulting wire rate.
pub struct Timing {
    divider: u16,
}
impl Timing {
    /// Select the camera fast path on bus 2 only.
    pub fn for_bus(nr: i32) -> Self {
        Self {
            divider: if nr == 2 { 0x0101 } else { 0x0404 },
        }
    }
    fn hz(self) -> i64 {
        if self.divider == 0x0101 {
            975_000
        } else {
            390_000
        }
    }
    fn timeout(self, bytes: usize) -> i64 {
        25_200_000 + (bytes as i64).saturating_mul(9_000_000_000) / self.hz()
    }
}

/// AP and CCU registers require 16-bit operations, except the byte FIFO.
pub trait Window: Delay {
    /// Read a 16-bit register at a byte offset.
    fn read(&mut self, reg: usize) -> u16;
    /// Write a 16-bit register at a byte offset.
    fn write(&mut self, reg: usize, value: u16);
    /// Pop one FIFO byte.
    fn read_byte(&mut self, reg: usize) -> u8;
    /// Push one FIFO byte.
    fn write_byte(&mut self, reg: usize, value: u8);
    /// Monotonic time in nanoseconds.
    fn now_ns(&self) -> i64;
    /// Program static timing with interrupts masked.
    fn configure(&mut self, timing: Timing) {
        // 124.8 MHz source, 32 steps per half cycle. I2C2 uses div 2
        // (975 kHz), I2C4/8/9 div 5 (390 kHz).
        self.write(IRQ_MASK, 0);
        self.write(DIVIDER, timing.divider);
        self.write(TIMING, 0x1f);
        self.write(LTIMING, 0x1f);
        self.write(HS, 0);
        self.write(IO_CFG, 3);
        self.write(EXT, 0x1800);
        self.write(DELAY, 2);
    }
}

/// Prime the CCU window without starting an operation.
pub fn ccu_enable(w: &mut impl Window, timing: Timing) -> HwResult {
    if w.read(START) & 1 != 0 {
        return Err(HwError::Busy);
    }
    w.configure(timing);
    w.write(CONTROL, CTRL_WRITE);
    w.write(STATUS, 0x1ff);
    w.write(FIFO_CLR, 5);
    w.write(LEN, 1);
    w.write(COUNT, 1);
    w.write(MCU_INTR, 2);
    w.write(IRQ_MASK, COMPLETE | (1 << 3) | (1 << 5) | (1 << 8));
    Ok(())
}
/// Drain and mask CCU interrupts before releasing clock references.
pub fn ccu_disable(w: &mut impl Window) -> HwResult {
    let start = w.now_ns();
    let rc = loop {
        if w.read(START) & 1 == 0 {
            break Ok(());
        }
        if w.now_ns().wrapping_sub(start) >= 2_000_000_000 {
            break Err(HwError::Timeout);
        }
        w.delay_us(20_000);
    };
    w.write(IRQ_MASK, 0);
    rc
}

/// The coherent buffer is accessed only with the channel stopped.
pub trait Channel: Mmio {
    /// Coherent device address.
    fn addr(&self) -> u64;
    /// Shared TX/RX buffer size in bytes.
    fn capacity(&self) -> usize;
    /// Copy a write into the stopped channel buffer.
    fn stage(&mut self, off: usize, bytes: &[u8]) -> HwResult;
    /// Read completed DMA data.
    fn received(&self, len: usize) -> HwResult<&[u8]>;
}
fn quiesce(dma: &mut impl Channel, delay: &mut impl Delay) -> HwResult {
    if dma.read32(DMA_EN)? & 1 != 0 {
        dma.write32(DMA_RST, 1)?;
        delay.delay_us(5);
        if dma.read32(DMA_EN)? & 1 != 0 {
            return Err(HwError::Busy);
        }
    }
    Ok(())
}
fn start_dma(dma: &mut impl Channel, tx: usize, rx: usize) -> HwResult {
    let addr = dma.addr();
    // MT6893 DMA v1. WRRD consumes the TX bytes before reusing the same
    // coherent buffer for RX. writel orders buffer stores before DMA_EN.
    dma.write32(DMA_INT_FLAG, 0)?;
    let dir = if tx == 0 {
        1
    } else if rx != 0 {
        DMA_DIR_CHANGE
    } else {
        0
    };
    dma.write32(DMA_CON, DMA_ASYNC_SKIP | dir)?;
    if tx != 0 {
        dma.write32(DMA_TX, addr as u32)?;
        dma.write32(DMA_TX_HIGH, (addr >> 32) as u32)?;
        dma.write32(DMA_TX_LEN, tx as u32)?;
    }
    if rx != 0 {
        dma.write32(DMA_RX, addr as u32)?;
        dma.write32(DMA_RX_HIGH, (addr >> 32) as u32)?;
        dma.write32(DMA_RX_LEN, rx as u32)?;
    }
    dma.write32(DMA_EN, 1)?;
    Ok(())
}

#[derive(Clone, Copy)]
/// Metadata for one I²C message.
pub struct Message {
    /// Seven-bit target address.
    pub addr: u16,
    /// Linux I²C message flags.
    pub flags: u16,
    /// Byte length of this phase.
    pub len: u16,
}

impl Message {
    fn read(self) -> bool {
        self.flags & RD != 0
    }
    fn combined(self, next: Self) -> bool {
        self.flags & (RD | STOP) == 0 && next.read() && self.addr == next.addr
    }
}

/// Synchronous access to adapter-owned message buffers.
pub trait Messages {
    /// Number of messages.
    fn count(&self) -> usize;
    /// Stable metadata for a message index.
    fn message(&self, i: usize) -> Message;
    /// Borrow one write payload during staging.
    fn tx(&self, i: usize) -> &[u8];
    /// Store one completed read.
    fn receive(&mut self, i: usize, bytes: &[u8]) -> HwResult;
}

// Never absorb the write of a repeated-START pair into a preceding batch.
fn group(msgs: &impl Messages, start: usize, capacity: usize) -> usize {
    let first = msgs.message(start);
    let left = msgs.count() - start;
    if first.read() {
        return 1;
    }
    if left > 1 && first.combined(msgs.message(start + 1)) {
        return 2;
    }
    let mut n = 1;
    while n < left && n < 255 && (n + 1) * first.len as usize <= capacity {
        let i = start.saturating_add(n);
        let next = msgs.message(i);
        if msgs.message(i.saturating_sub(1)).flags & STOP != 0
            || next.read()
            || next.addr != first.addr
            || next.len != first.len
            || (n + 1 < left && next.combined(msgs.message(i.saturating_add(1))))
        {
            break;
        }
        n += 1;
    }
    n
}

/// AP transfer state, serialized by the adapter lock.
pub struct Engine {
    timing: Timing,
    configured: bool,
}

impl Engine {
    /// Create an unconfigured controller.
    pub fn new(timing: Timing) -> Self {
        Self {
            timing,
            configured: false,
        }
    }

    /// Validate and issue all operations in bus order.
    pub fn execute(
        &mut self,
        ap: &mut impl Window,
        dma: &mut impl Channel,
        msgs: &mut impl Messages,
    ) -> HwResult {
        if msgs.count() == 0 {
            return Err(HwError::Invalid);
        }
        // Reject malformed trailing messages before performing any writes.
        for i in 0..msgs.count() {
            let m = msgs.message(i);
            if m.flags & !(RD | DMA_SAFE | STOP) != 0 || m.addr > 0x7f || m.len == 0 {
                return Err(HwError::Errno(-95)); // EOPNOTSUPP
            }
            if m.len as usize > dma.capacity() || (!m.read() && msgs.tx(i).len() != m.len as usize)
            {
                return Err(HwError::Invalid);
            }
        }
        let mut i = 0;
        while i < msgs.count() {
            let count = group(msgs, i, dma.capacity());
            self.run(ap, dma, msgs, i, count)?;
            i += count;
        }
        Ok(())
    }

    fn run(
        &mut self,
        ap: &mut impl Window,
        dma: &mut impl Channel,
        msgs: &mut impl Messages,
        i: usize,
        count: usize,
    ) -> HwResult {
        let first = msgs.message(i);
        let last_index = i
            .checked_add(count)
            .and_then(|n| n.checked_sub(1))
            .ok_or(HwError::Invalid)?;
        let last = msgs.message(last_index);
        let rx = if last.read() { last.len as usize } else { 0 };
        let writes = count
            .checked_sub(usize::from(last.read()))
            .ok_or(HwError::Invalid)?;
        let tx = writes
            .checked_mul(first.len as usize)
            .ok_or(HwError::Range)?;
        let combined = tx != 0 && rx != 0;
        let use_dma = tx > FIFO_SIZE || rx > FIFO_SIZE;
        if ap.read(START) & 1 != 0 {
            return Err(HwError::Busy);
        }
        if !self.configured {
            ap.configure(self.timing);
            self.configured = true;
        }
        let mut control = if combined { CTRL_WRRD } else { CTRL_WRITE };
        if use_dma {
            quiesce(dma, ap)?;
            control |= CTRL_DMA;
        }
        ap.write(CONTROL, control);
        ap.write(TARGET, (first.addr << 1) | u16::from(first.read()));
        ap.write(STATUS, 0x1ff);
        ap.write(FIFO_CLR, 5);
        ap.write(LEN, first.len);
        ap.write(AUX_LEN, if combined { last.len } else { 0 });
        ap.write(COUNT, count as u16);
        for j in 0..writes {
            let data = msgs.tx(i.checked_add(j).ok_or(HwError::Range)?);
            if use_dma {
                dma.stage(
                    j.checked_mul(first.len as usize).ok_or(HwError::Range)?,
                    data,
                )?;
            } else {
                for &value in data {
                    ap.write_byte(DATA, value);
                }
            }
        }
        if use_dma {
            start_dma(dma, tx, rx)?;
        }
        ap.write(START, 1);
        if let Err(err) = self.wait(
            ap,
            dma,
            use_dma,
            tx.saturating_add(rx).saturating_add(count),
        ) {
            self.configured = false;
            if use_dma {
                quiesce(dma, ap)?;
            }
            return Err(err);
        }
        if rx != 0 {
            let mut fifo = [0; FIFO_SIZE];
            let data = if use_dma {
                dma.received(rx)?
            } else {
                for byte in &mut fifo[..rx] {
                    *byte = ap.read_byte(DATA);
                }
                &fifo[..rx]
            };
            msgs.receive(last_index, data)?;
        }
        Ok(())
    }

    fn wait(
        &self,
        ap: &mut impl Window,
        dma: &mut impl Channel,
        use_dma: bool,
        bytes: usize,
    ) -> HwResult {
        let start = ap.now_ns();
        let limit = self.timing.timeout(bytes);
        loop {
            let status = ap.read(STATUS);
            let elapsed = ap.now_ns().wrapping_sub(start);
            let result = if status & XFER_ERR != 0 {
                Err(HwError::Errno(-121)) // EREMOTEIO takes priority over COMPLETE
            } else if status & COMPLETE != 0 && (!use_dma || dma.read32(DMA_EN)? & 1 == 0) {
                Ok(())
            } else if elapsed >= limit {
                Err(HwError::Timeout)
            } else {
                ap.delay_us(if elapsed < 200_000 { 2 } else { 10 });
                continue;
            };
            ap.write(STATUS, status);
            return result;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{Access::*, MockDelay, MockMmio};
    use std::{vec, vec::Vec};

    #[derive(Default)]
    struct Port(MockMmio, MockDelay);
    impl Delay for Port {
        fn delay_us(&mut self, us: u32) {
            self.1.delay_us(us);
        }
    }
    impl Window for Port {
        fn read(&mut self, r: usize) -> u16 {
            self.0.read32(r).unwrap() as u16
        }
        fn write(&mut self, r: usize, v: u16) {
            self.0.write32(r, v.into()).unwrap();
            if matches!(r, START | STATUS) {
                self.0.regs.insert(r, 0);
            }
        }
        fn read_byte(&mut self, r: usize) -> u8 {
            assert_eq!(r, DATA);
            self.read(r) as u8
        }
        fn write_byte(&mut self, r: usize, v: u8) {
            assert_eq!(r, DATA);
            self.write(r, v.into());
        }
        fn now_ns(&self) -> i64 {
            self.1.elapsed_us as i64 * 1000
        }
    }

    #[derive(Default)]
    struct Dma(MockMmio, [u8; 32]);
    impl Mmio for Dma {
        fn read32(&mut self, r: usize) -> HwResult<u32> {
            self.0.read32(r)
        }
        fn write32(&mut self, r: usize, v: u32) -> HwResult {
            self.0.write32(r, v)
        }
    }
    impl Channel for Dma {
        fn addr(&self) -> u64 {
            0xa_3456_7890
        }
        fn capacity(&self) -> usize {
            self.1.len()
        }
        fn stage(&mut self, i: usize, b: &[u8]) -> HwResult {
            self.1[i..i + b.len()].copy_from_slice(b);
            Ok(())
        }
        fn received(&self, n: usize) -> HwResult<&[u8]> {
            Ok(&self.1[..n])
        }
    }
    type Msgs = Vec<(u16, Vec<u8>)>;
    impl Messages for Msgs {
        fn count(&self) -> usize {
            self.len()
        }
        fn message(&self, i: usize) -> Message {
            Message {
                addr: 0x28,
                flags: self[i].0,
                len: self[i].1.len() as u16,
            }
        }
        fn tx(&self, i: usize) -> &[u8] {
            &self[i].1
        }
        fn receive(&mut self, i: usize, b: &[u8]) -> HwResult {
            self[i].1.copy_from_slice(b);
            Ok(())
        }
    }
    #[test]
    fn fast_path_and_wr_rd_sequence() {
        for nr in [2, 4, 8, 9] {
            let timing = Timing::for_bus(nr);
            let mut engine = Engine::new(timing);
            let mut port = Port::default();
            let mut dma = Dma::default();
            port.0.script(STATUS, [Ok(0), Ok(1), Ok(1)]);
            port.0.script(DATA, [Ok(0x55), Ok(0x66)]);
            let mut msgs = vec![(DMA_SAFE, vec![0x24]), (RD, vec![0, 0])];
            engine.execute(&mut port, &mut dma, &mut msgs).unwrap();
            assert_eq!(msgs[1].1, [0x55, 0x66]);
            assert_eq!(port.1.elapsed_us, 2);
            assert_eq!(port.0.regs[&DIVIDER], if nr == 2 { 0x101 } else { 0x404 });
            assert_eq!(timing.hz(), if nr == 2 { 975_000 } else { 390_000 });
            assert_eq!(
                &port.0.log[9..18],
                &[
                    Write(0x10, 0x3a),
                    Write(4, 0x50),
                    Write(12, 0x1ff),
                    Write(0x38, 5),
                    Write(0x14, 1),
                    Write(0x44, 2),
                    Write(0x18, 2),
                    Write(0, 0x24),
                    Write(0x24, 1)
                ]
            );
            port.0.log.clear();
            engine
                .execute(&mut port, &mut dma, &mut vec![(RD, vec![0])])
                .unwrap();
            assert_eq!(port.0.regs[&TARGET], 0x51);
            assert!(!port.0.log.contains(&Write(TIMING, 31)));
            assert!(!port.0.regs.contains_key(&MCU_INTR));
            assert!(dma.0.log.is_empty());
        }
    }
    #[test]
    fn batch_boundaries_and_validation() {
        let mut msgs = vec![(0, vec![1]); 260];
        assert_eq!(group(&msgs, 0, 500), 255);
        assert_eq!(group(&msgs, 0, 32), 32);
        msgs[2].0 = RD;
        assert_eq!(group(&msgs, 0, 32), 1);
        assert_eq!(group(&msgs, 1, 32), 2);
        msgs[1].0 = STOP;
        assert_eq!(group(&msgs, 0, 32), 2);
        assert_eq!(group(&msgs, 1, 32), 1);
        let mut engine = Engine::new(Timing::for_bus(9));
        let mut port = Port::default();
        for invalid in [(0, vec![]), (0, vec![0; 33]), (0x10, vec![0])] {
            msgs[259] = invalid;
            assert!(engine
                .execute(&mut port, &mut Dma::default(), &mut msgs)
                .is_err());
            assert!(port.0.log.is_empty());
        }
    }

    #[test]
    fn dma_direction_high_address_and_completion_fence() {
        let mut engine = Engine::new(Timing::for_bus(2));
        for (mut msgs, dir) in [
            (vec![(0, vec![7; 5]); 2], 0),
            (vec![(RD, vec![0; 9])], 1),
            (vec![(0, vec![6]), (RD, vec![0; 9])], 512),
        ] {
            let mut port = Port::default();
            let mut dma = Dma::default();
            port.0.script(STATUS, [Ok(1), Ok(1)]);
            dma.0.script(DMA_EN, [Ok(0), Ok(1), Ok(0)]);
            engine.execute(&mut port, &mut dma, &mut msgs).unwrap();
            assert_eq!(dma.0.regs[&DMA_CON], dir | 0x14);
            assert_eq!(port.1.elapsed_us, 2);
            if dir != 1 {
                assert_eq!(dma.0.regs[&DMA_TX_HIGH], 10);
            }
            if dir != 0 {
                assert_eq!(dma.0.regs[&DMA_RX_HIGH], 10);
                assert_eq!(dma.0.regs[&DMA_RX_LEN], 9);
            }
            if dir == 0 {
                assert_eq!(dma.1[..10], [7; 10]);
            }
        }
    }

    #[test]
    fn busy_nack_timeout_and_channel_recovery() {
        let mut engine = Engine::new(Timing::for_bus(9));
        let mut port = Port::default();
        let mut dma = Dma::default();
        let mut msgs = vec![(0, vec![1])];
        port.0.script(START, [Ok(1)]);
        assert_eq!(
            engine.execute(&mut port, &mut dma, &mut msgs),
            Err(HwError::Busy)
        );
        assert_eq!(port.0.log.len(), 1);
        for bit in [1, 2, 3, 5, 8] {
            port.0.script(STATUS, [Ok(1 | (1 << bit))]);
            assert_eq!(
                engine.execute(&mut port, &mut dma, &mut msgs),
                Err(HwError::Errno(-121))
            );
            assert!(!engine.configured);
        }
        assert_eq!(
            engine.execute(&mut port, &mut dma, &mut msgs),
            Err(HwError::Timeout)
        );
        assert!(port.1.elapsed_us >= 25200);
        dma.0.regs.insert(DMA_EN, 1);
        assert_eq!(
            engine.execute(&mut port, &mut dma, &mut vec![(0, vec![1; 9])]),
            Err(HwError::Busy)
        );
        assert_eq!(dma.0.regs[&DMA_RST], 1);
    }
    #[test]
    fn ccu_is_primed_without_start_and_masked_on_timeout() {
        let mut ccu = Port::default();
        ccu_enable(&mut ccu, Timing::for_bus(2)).unwrap();
        assert_eq!(ccu.0.regs[&MCU_INTR], 2);
        assert!(!ccu.0.regs.contains_key(&START));
        ccu.0.regs.insert(START, 1);
        assert_eq!(ccu_disable(&mut ccu), Err(HwError::Timeout));
        assert_eq!(ccu.1.elapsed_us, 2_000_000);
        assert_eq!(ccu.0.regs[&IRQ_MASK], 0);
    }
}
