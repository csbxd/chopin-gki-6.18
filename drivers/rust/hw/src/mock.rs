// SPDX-License-Identifier: GPL-2.0-only
//! Host-only bus doubles. Script exhaustion on serial buses is an error.
#![forbid(unsafe_code)]
use crate::hw_traits::*;
use std::{
    collections::{BTreeMap, VecDeque},
    vec,
    vec::Vec,
};

#[derive(Debug, Eq, PartialEq)]
pub enum Access {
    Read(usize, HwResult<u32>),
    Write(usize, u32),
}

#[derive(Default)]
pub struct MockMmio {
    pub regs: BTreeMap<usize, u32>,
    pub log: Vec<Access>,
    reads: BTreeMap<usize, VecDeque<HwResult<u32>>>,
}

impl MockMmio {
    pub fn script(&mut self, off: usize, values: impl IntoIterator<Item = HwResult<u32>>) {
        self.reads.entry(off).or_default().extend(values);
    }
}

impl Mmio for MockMmio {
    fn read32(&mut self, off: usize) -> HwResult<u32> {
        let result = self
            .reads
            .get_mut(&off)
            .and_then(VecDeque::pop_front)
            .unwrap_or_else(|| Ok(*self.regs.get(&off).unwrap_or(&0)));
        self.log.push(Access::Read(off, result));
        result
    }

    fn write32(&mut self, off: usize, val: u32) -> HwResult {
        self.log.push(Access::Write(off, val));
        self.regs.insert(off, val);
        Ok(())
    }
}

#[derive(Default)]
pub struct MockDelay {
    pub elapsed_us: u64,
}

impl Delay for MockDelay {
    fn delay_us(&mut self, us: u32) {
        self.elapsed_us += u64::from(us);
    }
}

fn receive(replies: &mut VecDeque<HwResult<Vec<u8>>>, rx: &mut [u8]) -> HwResult {
    let reply = replies.pop_front().ok_or(HwError::Io)??;
    if reply.len() != rx.len() {
        return Err(HwError::Invalid);
    }
    rx.copy_from_slice(&reply);
    Ok(())
}

#[derive(Default)]
pub struct MockI2c {
    pub log: Vec<(u16, Vec<u8>, usize)>,
    pub replies: VecDeque<HwResult<Vec<u8>>>,
}

impl I2cBus for MockI2c {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        self.log.push((addr, tx.to_vec(), rx.len()));
        receive(&mut self.replies, rx)
    }
}

#[derive(Default)]
pub struct MockSpi {
    pub log: Vec<Vec<u8>>,
    pub replies: VecDeque<HwResult<Vec<u8>>>,
}

impl SpiBus for MockSpi {
    fn transfer(&mut self, tx: &[u8], rx: &mut [u8]) -> HwResult {
        if tx.len() != rx.len() {
            return Err(HwError::Invalid);
        }
        self.log.push(tx.to_vec());
        receive(&mut self.replies, rx)
    }
}

#[derive(Default)]
pub struct MockRegmap(pub MockMmio);

impl Regmap for MockRegmap {
    fn read(&mut self, reg: u32) -> HwResult<u32> {
        self.0.read32(reg as usize)
    }

    fn write(&mut self, reg: u32, val: u32) -> HwResult {
        self.0.write32(reg as usize, val)
    }

    fn update_bits(&mut self, reg: u32, mask: u32, val: u32) -> HwResult {
        self.0.update32(reg as usize, mask, val)
    }
}

#[derive(Default)]
pub struct MockSmc {
    pub log: Vec<(u32, [u64; 7])>,
    pub replies: VecDeque<HwResult<[u64; 4]>>,
}

impl Smc for MockSmc {
    fn call(&mut self, function: u32, args: [u64; 7]) -> HwResult<[u64; 4]> {
        self.log.push((function, args));
        self.replies.pop_front().ok_or(HwError::Io)?
    }
}

#[test]
fn poll_checks_mask_and_delays_only_between_reads() {
    let mut io = MockMmio::default();
    let mut delay = MockDelay::default();
    io.script(4, [Ok(1), Ok(2), Ok(0x83), Err(HwError::Busy)]);
    assert_eq!(io.poll_until(4, 3, 3, 7, 4, &mut delay), Ok(0x83));
    assert_eq!(delay.elapsed_us, 14);
    assert_eq!(io.poll_until(4, 3, 3, 7, 4, &mut delay), Err(HwError::Busy));
    assert_eq!(
        io.poll_until(4, 3, 3, 7, 2, &mut delay),
        Err(HwError::Timeout)
    );
    assert_eq!(
        io.poll_until(4, 3, 3, 7, 0, &mut delay),
        Err(HwError::Timeout)
    );
    assert_eq!(delay.elapsed_us, 21);
    assert_eq!(io.log.len(), 6);
}

#[test]
fn serial_transfers_record_frames_and_propagate_failures() {
    let mut i2c = MockI2c::default();
    let mut spi = MockSpi::default();
    let mut rx = [0; 2];
    i2c.replies.extend([Ok(vec![1, 2]), Err(HwError::Again)]);
    i2c.write_read(0x52, &[7], &mut rx).unwrap();
    assert_eq!(rx, [1, 2]);
    assert_eq!(i2c.write(0x52, &[9]), Err(HwError::Again));
    assert_eq!(i2c.log, [(0x52, vec![7], 2), (0x52, vec![9], 0)]);
    spi.replies.extend([Ok(vec![3, 4]), Ok(vec![1])]);
    spi.transfer(&[5, 6], &mut rx).unwrap();
    assert_eq!(rx, [3, 4]);
    assert_eq!(spi.transfer(&[0; 2], &mut rx), Err(HwError::Invalid));
    assert_eq!(spi.log, [vec![5, 6], vec![0, 0]]);
}

#[test]
fn regmap_and_monitor_preserve_bits_and_arguments() {
    let mut map = MockRegmap::default();
    map.write(3, 0xf0).unwrap();
    map.update_bits(3, 0xf, 0x123).unwrap();
    assert_eq!(map.read(3), Ok(0xf3));
    let mut smc = MockSmc::default();
    smc.replies.push_back(Ok([1, 2, 3, 4]));
    assert_eq!(smc.call(42, [7; 7]), Ok([1, 2, 3, 4]));
    assert_eq!(smc.log, [(42, [7; 7])]);
    assert_eq!(smc.call(0, [0; 7]), Err(HwError::Io));
}

#[test]
fn linux_errors_are_negative_and_preserve_adapter_errors() {
    use HwError::*;
    assert_eq!(
        [Io, Timeout, Invalid, Busy, NoDev, Range, Again, Errno(-517)].map(|err| err.to_errno()),
        [-5, -110, -22, -16, -19, -34, -11, -517]
    );
}
