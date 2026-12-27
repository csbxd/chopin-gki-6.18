// SPDX-License-Identifier: GPL-2.0-only
//! K10A board fixtures. The off-state bytes are two 4.14 sysfs dumps.
//! Only the optional settled PPS stimulus and the switching bit are simulated.
use chopin_hw::{
    cp::{control, Pump, Request, MASTER, SLAVE},
    hw_traits::{Delay, HwError, HwResult, I2cBus},
};
use std::{cell::RefCell, rc::Rc};

const MASTER_USB: [u8; 55] = [
    0x2e, 0, 0x32, 0, 0, 0x1a, 0x79, 0, 0x0b, 0, 0x20, 0x44, 7, 6, 0, 1, 0, 0, 0x40, 0x51, 0x80,
    0x21, 0, 2, 5, 2, 3, 0xc2, 0x0c, 0xf7, 0x0c, 0xd5, 0, 1, 0, 0, 0, 0, 0, 0x47, 0, 0, 0, 0xe0, 0,
    0, 8, 0x50, 8, 0, 0x90, 0x45, 3, 4, 0x40,
];
const SLAVE_USB: [u8; 55] = [
    0x2e, 0, 0x32, 0, 0, 0x1a, 0x79, 0, 0x0b, 0, 0x20, 0x44, 7, 6, 0, 1, 0, 0, 0x40, 0x51, 0x80,
    0x21, 0, 1, 4, 0xf5, 3, 0xb6, 0x0d, 0xc8, 0x0c, 0xd8, 0, 1, 0, 0, 0, 0, 0, 0x56, 0, 0, 0, 0xe0,
    0, 0, 8, 0x50, 8, 0, 0x90, 0x45, 3, 0x44, 0x40,
];
const ENTRY: Request = Request {
    mv: 8580,
    vbat: 4140,
    dual: true,
    start: true,
    max_ibat: 6000,
};
struct Device {
    addr: u16,
    regs: [u8; 55],
    writes: Vec<(u8, u8)>,
    stuck: Option<u8>,
    defer_start: bool,
    pending: Option<u8>,
}
#[derive(Clone)]
struct Bus(Rc<RefCell<Device>>);
impl Bus {
    fn new(addr: u16) -> Self {
        let regs = if addr == MASTER {
            MASTER_USB
        } else {
            SLAVE_USB
        };
        Self(Rc::new(RefCell::new(Device {
            addr,
            regs,
            writes: vec![],
            stuck: None,
            defer_start: false,
            pending: None,
        })))
    }
    fn settle(&self) {
        let mut dev = self.0.borrow_mut();
        dev.regs[0x0a] = 0;
        dev.regs[0x18..=0x19].copy_from_slice(&2288u16.to_be_bytes());
    }
    fn probe(&self) -> Pump<Self> {
        let addr = self.0.borrow().addr;
        Pump::detect(self.clone(), addr).unwrap()
    }
    fn off(&self) -> bool {
        self.0.borrow().regs[0x0c] & 0x80 == 0
    }
}
impl I2cBus for Bus {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        let mut d = self.0.borrow_mut();
        assert_eq!(addr, d.addr);
        let reg = tx[0] as usize;
        if let [r, v] = *tx {
            assert!(rx.is_empty());
            d.writes.push((r, v));
            if r == 0x0c && d.defer_start {
                if v & 0x80 != 0 {
                    d.pending = Some(v);
                    return Ok(());
                }
                d.pending = None;
            }
            if Some(r) != d.stuck && !matches!(r, 1 | 3 | 7 | 9 | 0x2a) {
                d.regs[reg] = v;
                if r == 0x0c {
                    d.regs[0x0a] = if v & 0x80 == 0 { 0 } else { 4 };
                }
            }
        } else {
            rx.copy_from_slice(&d.regs[reg..reg + rx.len()]);
        }
        Ok(())
    }
}
#[derive(Default)]
struct Wait(u32);
impl Delay for Wait {
    fn delay_us(&mut self, us: u32) {
        self.0 += us;
    }
}
#[test]
fn low_vbus_cannot_start_the_pumps() {
    let (m, s) = (Bus::new(MASTER), Bus::new(SLAVE));
    let (mut master, mut slave) = (m.probe(), s.probe());
    for (p, mv) in [(&mut master, 4807), (&mut slave, 4758)] {
        let t = p.sample().unwrap();
        assert_eq!((t.part, t.vbus, t.enabled), (0x51, mv, false));
    }
    assert_eq!(
        control(&mut master, &mut slave, ENTRY, &mut Wait::default()),
        Err(HwError::Range)
    );
    for bus in [m, s] {
        assert!(bus.off());
        assert!(bus
            .0
            .borrow()
            .writes
            .iter()
            .all(|&(r, v)| r != 0x0c || v & 128 == 0));
    }
}
#[test]
fn settled_entry_skips_reserved_addresses_and_a_fault_stops_both() {
    for faulty in [MASTER, SLAVE] {
        let (m, s) = (Bus::new(MASTER), Bus::new(SLAVE));
        m.settle();
        s.settle();
        let (mut master, mut slave) = (m.probe(), s.probe());
        let mut wait = Wait::default();
        control(&mut master, &mut slave, ENTRY, &mut wait).unwrap();
        assert_eq!(wait.0, 60000);
        for bus in [&m, &s] {
            assert!(!bus.off());
            let d = bus.0.borrow();
            assert!(d
                .writes
                .iter()
                .all(|&(r, _)| !matches!(r, 1 | 3 | 7 | 9 | 0x2a)));
            assert_eq!(
                [d.regs[0], d.regs[2], d.regs[6], d.regs[8]],
                [0x2e, 0x32, 0x78, 0x0b]
            );
            assert_eq!(d.regs[0x0b] & 0x87, 2);
        }
        let b = if faulty == MASTER { &m } else { &s };
        b.0.borrow_mut().regs[0x10] = 0x40;
        assert_eq!(
            control(
                &mut master,
                &mut slave,
                Request {
                    start: false,
                    ..ENTRY
                },
                &mut wait
            ),
            Err(HwError::Range)
        );
        assert!(m.off() && s.off());
    }
}
#[test]
fn failed_real_protection_readback_never_enables_a_peer() {
    for faulty in [MASTER, SLAVE] {
        let (m, s) = (Bus::new(MASTER), Bus::new(SLAVE));
        m.settle();
        s.settle();
        let b = if faulty == MASTER { &m } else { &s };
        b.0.borrow_mut().stuck = Some(6);
        let mut wait = Wait::default();
        assert_eq!(
            control(&mut m.probe(), &mut s.probe(), ENTRY, &mut wait),
            Err(HwError::Io)
        );
        assert_eq!(wait.0, 0);
        assert!(m.off() && s.off());
    }
}

// The phone returned standby on the early read, then showed 0x87/0x04.
// Only advance the chip clock on a real delay in the production path.
struct StartDelay<'a> {
    bus: &'a Bus,
    elapsed: u32,
    latch_after: u32,
}
impl Delay for StartDelay<'_> {
    fn delay_us(&mut self, us: u32) {
        self.elapsed += us;
        let mut dev = self.bus.0.borrow_mut();
        if self.elapsed >= self.latch_after {
            if let Some(ctrl) = dev.pending.take() {
                dev.regs[0x0c] = ctrl;
                dev.regs[0x0a] = 4;
            }
        }
    }
}

#[test]
fn sc8551a_waits_before_verification_and_cancels_an_unconfirmed_start() {
    for addr in [MASTER, SLAVE] {
        for latch_after in [30_000, 131_000, 180_000] {
            let bus = Bus::new(addr);
            bus.settle();
            bus.0.borrow_mut().defer_start = true;
            let mut pump = bus.probe();
            let mut wait = StartDelay {
                bus: &bus,
                elapsed: 0,
                latch_after,
            };
            let result = pump.enable(true, &mut wait);
            assert_eq!(wait.elapsed, latch_after.div_ceil(30_000).min(5) * 30_000);
            if latch_after <= 150_000 {
                assert_eq!(result, Ok(()));
                assert!(!bus.off());
                assert_eq!(bus.0.borrow().regs[0x0b] & 0x8f, 2);
                pump.disable().unwrap();
            } else {
                assert_eq!(result, Err(HwError::Io));
                // A delayed request cannot go live after the failure path.
                wait.delay_us(120_000);
            }
            assert!(bus.off());
            let dev = bus.0.borrow();
            assert_eq!(dev.pending, None);
            assert!(dev
                .writes
                .ends_with(&[(0x0c, 0x87), (0x0c, 7), (0x0b, 0x46)]));
        }
    }
}

#[test]
fn sc8551a_rejects_fault_after_start_and_keeps_watchdog_if_still_switching() {
    for r in [0x0d, 0x10, 0x11] {
        let bus = Bus::new(MASTER);
        bus.settle();
        bus.0.borrow_mut().regs[r] = 0x80;
        let mut pump = bus.probe();
        assert_eq!(pump.enable(true, &mut Wait::default()), Err(HwError::Io));
        assert!(bus.off());
    }
    let bus = Bus::new(MASTER);
    let mut pump = bus.probe();
    bus.0.borrow_mut().regs[0x0a] = 4;
    bus.0.borrow_mut().regs[0x0b] = 0x42;
    assert_eq!(pump.disable(), Err(HwError::Busy));
    assert_eq!(bus.0.borrow().regs[0x0b], 0x42);
}

#[test]
fn sc8551a_pending_start_aborts_on_first_bad_status_without_retry() {
    for (reg, value) in [(0x0a, 0x20), (0x0d, 0x80), (0x10, 2), (0x11, 8)] {
        let bus = Bus::new(MASTER);
        bus.settle();
        bus.0.borrow_mut().defer_start = true;
        bus.0.borrow_mut().regs[reg] = value;
        let mut pump = bus.probe();
        let mut wait = StartDelay {
            bus: &bus,
            elapsed: 0,
            latch_after: 90_000,
        };
        assert_eq!(pump.enable(true, &mut wait), Err(HwError::Io));
        assert_eq!(wait.elapsed, 30_000);
        wait.delay_us(150_000);
        assert!(bus.off());
        let dev = bus.0.borrow();
        assert_eq!(dev.pending, None);
        assert!(dev
            .writes
            .ends_with(&[(0x0c, 0x87), (0x0c, 7), (0x0b, 0x46)]));
    }
}
