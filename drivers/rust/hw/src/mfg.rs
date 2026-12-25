// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 Mali-G77 power islands, VGPU sequencing and MFGPLL frequency hopping.
#![forbid(unsafe_code)]

use crate::hw_traits::{Delay, HwError, HwResult, Mmio};

/// Regulator operations. Voltage units are microvolts.
pub trait Supply {
    /// Request an exact voltage.
    fn set_uv(&mut self, uv: u32) -> HwResult;
    /// Read back the buck voltage.
    fn uv(&mut self) -> HwResult<u32>;
    /// Take a regulator enable reference.
    fn enable(&mut self) -> HwResult;
    /// Drop the matching enable reference.
    fn disable(&mut self) -> HwResult;
    /// Check for a live bootloader rail or an incomplete enable.
    fn enabled(&mut self) -> HwResult<bool>;
}

#[derive(Clone, Copy)]
struct Opp {
    khz: u32,
    uv: u32,
    pos: u32,
}

impl Opp {
    const fn new(khz: u32, uv: u32, pos: u32) -> Self {
        Self { khz, uv, pos }
    }

    fn pcw(self) -> u32 {
        // The only dividers in the segment-1 table are /4 and /8.
        let scale = if self.pos == 3 { 1 << 17 } else { 1 << 16 };
        ((u64::from(self.khz) * scale + 13000) / 26000) as u32
    }
}

// Segment 1, gpufreq_opp_dump. The divider boundary is between 370 and 390 MHz.
const OPPS: [Opp; 33] = [
    Opp::new(350000, 550000, 3),
    Opp::new(370000, 556250, 3),
    Opp::new(390000, 556250, 2),
    Opp::new(410000, 562500, 2),
    Opp::new(431000, 568750, 2),
    Opp::new(451000, 575000, 2),
    Opp::new(471000, 575000, 2),
    Opp::new(492000, 581250, 2),
    Opp::new(512000, 581250, 2),
    Opp::new(532000, 587500, 2),
    Opp::new(553000, 587500, 2),
    Opp::new(573000, 593750, 2),
    Opp::new(593000, 593750, 2),
    Opp::new(614000, 600000, 2),
    Opp::new(634000, 600000, 2),
    Opp::new(654000, 606250, 2),
    Opp::new(675000, 606250, 2),
    Opp::new(685000, 612500, 2),
    Opp::new(695000, 618750, 2),
    Opp::new(705000, 625000, 2),
    Opp::new(715000, 625000, 2),
    Opp::new(725000, 631250, 2),
    Opp::new(735000, 631250, 2),
    Opp::new(745000, 631250, 2),
    Opp::new(755000, 637500, 2),
    Opp::new(765000, 643750, 2),
    Opp::new(775000, 643750, 2),
    Opp::new(785000, 650000, 2),
    Opp::new(795000, 650000, 2),
    Opp::new(805000, 650000, 2),
    Opp::new(815000, 656250, 2),
    Opp::new(825000, 662500, 2),
    Opp::new(836000, 662500, 2),
];

fn find(hz: usize) -> Opp {
    let khz = hz.saturating_add(500) / 1000;
    OPPS.iter()
        .copied()
        .find(|o| o.khz as usize >= khz)
        .unwrap_or(OPPS[32])
}

/// CCF requests are in Hz. Round up to a supported operating point.
pub fn round_rate(hz: usize) -> usize {
    find(hz).khz as usize * 1000
}

const MUX_UPDATE: usize = 4;
const MUX_CFG: usize = 0x60;
struct SetClrGate {
    set: usize,
    clr: usize,
    mask: u32,
}

impl SetClrGate {
    fn gate(&self, io: &mut impl Mmio) -> HwResult {
        io.write32(self.set, self.mask)
    }

    fn ungate(&self, io: &mut impl Mmio) -> HwResult {
        io.write32(self.clr, self.mask)
    }
}

const HF_FMFG_CK: SetClrGate = SetClrGate {
    set: 0x64,
    clr: 0x68,
    mask: PDN,
};
// Clear the parent selector in the same W1C transaction as PDN.
const MUX_RESET: SetClrGate = SetClrGate {
    mask: SEL | PDN,
    ..HF_FMFG_CK
};
const SEL: u32 = 3 << 8;
const PDN: u32 = 1 << 15;
const PLL: u32 = 1 << 8;
const PARK: u32 = 3 << 8;
const UPDATE: u32 = 1 << 21;
const C0: usize = 0x268;
const C1: usize = 0x26c;
const C3: usize = 0x274;
const PCW: u32 = (1 << 22) - 1;
const POS: u32 = 7 << 24;
const TRIGGER: u32 = 1 << 31;
const FHCTL_HP_EN: usize = 0;
const ID: u32 = 1 << 6;
const CFG: usize = 0xb4;
const DDS: usize = 0xbc;
const DVFS: usize = 0xc0;
const MON: usize = 0xc4;

const PWR: usize = 0x308;
const STATUS: usize = 0x16c;
const STATUS2: usize = 0x170;
const RST: u32 = 1;
const ISO: u32 = 2;
const ON: u32 = 4;
const ON2: u32 = 8;
const CLK_DIS: u32 = 16;
const SRAM_PDN: u32 = 1 << 8;
const SRAM_ACK: u32 = 1 << 12;
const DOMAINS: usize = 7;
const SRAM_UV: u32 = 750000;

// MFG1: (SET, CLR, ACK, mask). Release stage 2 before stage 1.
const FENCES: [(usize, usize, usize, u32); 5] = [
    (0x2a8, 0x2ac, 0x258, 7 << 19),
    (0x714, 0x718, 0x724, 3 << 5),
    (0x2a0, 0x2a4, 0x228, 3 << 21),
    (0x714, 0x718, 0x724, 1 << 7),
    (0xbb8, 0xbbc, 0xbc4, (1 << 19) | (1 << 17)),
];

/// Independent MMIO regions from the board platform device.
pub struct Banks<M> {
    /// MFGCFG.
    pub base: M,
    /// SPM.
    pub spm: M,
    /// INFRACFG_AO bus protection.
    pub infra: M,
    /// TOPCKGEN.
    pub top: M,
    /// APMIXEDSYS.
    pub ap: M,
    /// FHCTL v2.
    pub fh: M,
}

/// Single GPU provider. The caller serializes all transitions.
pub struct Mfg<M, R, D> {
    io: Banks<M>,
    gpu: R,
    sram: R,
    delay: D,
    target: Opp,
    uv: u32,
    users: u32,
    powered: bool,
    gpu_on: bool,
    sram_on: bool,
    first_boot: bool,
}

impl<M: Mmio, R: Supply, D: Delay> Mfg<M, R, D> {
    /// Start with no regulator references; LK may have left the domain live.
    pub fn new(io: Banks<M>, gpu: R, sram: R, delay: D) -> Self {
        Self {
            io,
            gpu,
            sram,
            delay,
            target: OPPS[0],
            uv: 0,
            users: 0,
            powered: false,
            gpu_on: false,
            sram_on: false,
            first_boot: true,
        }
    }

    /// CCF keeps the selected rate while hardware is off.
    pub fn target_khz(&self) -> u32 {
        self.target.khz
    }

    /// Live frequency and voltage for the lockless Mali counters.
    pub fn live(&self) -> (u32, u32) {
        if self.powered {
            (self.target.khz, self.uv)
        } else {
            (0, 0)
        }
    }

    fn mux(&mut self, parent: u32) -> HwResult {
        let top = &mut self.io.top;
        MUX_RESET.ungate(top)?;
        top.write32(HF_FMFG_CK.set, parent)?;
        top.write32(MUX_UPDATE, UPDATE)?;
        self.delay.delay_us(1);
        top.poll_until(MUX_CFG, SEL | PDN, parent, 1, 101, &mut self.delay)?;
        Ok(())
    }

    fn pll_power(&mut self, on: bool) -> HwResult {
        let ap = &mut self.io.ap;
        if on {
            ap.update32(C3, 1, 1)?;
            self.delay.delay_us(1);
            ap.update32(C3, 2, 0)?;
            self.delay.delay_us(1);
            ap.update32(C0, 1, 1)?;
            self.delay.delay_us(20);
        } else {
            self.io.fh.update32(FHCTL_HP_EN, ID, 0)?;
            ap.update32(C0, 1, 0)?;
            ap.update32(C3, 2, 2)?;
            ap.update32(C3, 1, 0)?;
        }
        for left in (0..=100).rev() {
            if ap.read32(C0)? & 1 == u32::from(on) && ap.read32(C3)? & 3 == if on { 1 } else { 2 } {
                return Ok(());
            }
            if left != 0 {
                self.delay.delay_us(1);
            }
        }
        Err(HwError::Timeout)
    }

    fn init_hopper(&mut self) -> HwResult {
        let f = &mut self.io.fh;
        f.update32(FHCTL_HP_EN, ID, 0)?;
        f.update32(8, ID, ID)?;
        f.update32(12, ID, 0)?;
        f.update32(12, ID, ID)?;
        for reg in [CFG, DDS, DVFS] {
            f.write32(reg, 0)?;
        }
        f.write32(0x10, 0x0600_3c97)?;
        f.write32(0x14, 0x0600_3c97)
    }

    // While FHCTL owns the DDS, C1 retains only the live divider and flags.
    fn live_con1(&mut self) -> HwResult<u32> {
        let c = self.io.ap.read32(C1)?;
        if self.io.fh.read32(FHCTL_HP_EN)? & ID != 0 {
            return Ok((c & !PCW) | (self.io.fh.read32(MON)? & PCW));
        }
        Ok(c)
    }

    fn read_khz(&mut self) -> HwResult<u32> {
        let c = self.live_con1()?;
        let pos = (c & POS) >> 24;
        if pos > 4 || self.io.ap.read32(C0)? & 1 == 0 {
            return Ok(0);
        }
        let khz = (u64::from(c & PCW) * 26000) >> (14 + pos);
        Ok(((khz + 500) / 1000 * 1000) as u32)
    }

    fn hop(&mut self, pcw: u32) -> HwResult {
        let f = &mut self.io.fh;
        if f.read32(FHCTL_HP_EN)? & ID == 0 {
            let seed = self.io.ap.read32(C1)? & PCW;
            f.write32(DVFS, 0)?;
            f.write32(DDS, seed | TRIGGER)?;
            f.update32(CFG, 5, 5)?;
            f.update32(FHCTL_HP_EN, ID, ID)?;
        }
        f.write32(DVFS, pcw | TRIGGER)?;
        f.poll_until(MON, PCW, pcw, 2, 5001, &mut self.delay)?;
        Ok(())
    }

    fn parked(&mut self, opp: Opp) -> HwResult {
        let old = self.live_con1()?;
        self.mux(PARK)?;
        self.io.fh.update32(FHCTL_HP_EN, ID, 0)?;
        self.io.fh.write32(CFG, 0)?;
        let new = (old & !(PCW | POS)) | (opp.pos << 24) | opp.pcw();
        self.io.ap.write32(C1, new | TRIGGER)?;
        self.delay.delay_us(20);
        if self.read_khz()? != opp.khz {
            // After a power loss the old PCW may exceed the restored voltage.
            if self.powered {
                self.io.ap.write32(C1, old | TRIGGER)?;
                self.delay.delay_us(20);
                if self.read_khz()? == self.target.khz {
                    self.mux(PLL)?;
                }
            }
            return Err(HwError::Io);
        }
        self.mux(PLL)
    }

    fn vgpu(&mut self, uv: u32) -> HwResult {
        self.gpu.set_uv(uv)?;
        self.uv = self.gpu.uv()?;
        if self.uv != uv {
            return Err(HwError::Io);
        }
        Ok(())
    }

    /// Raise voltage first on the way up, lower it only after rate verification.
    pub fn set_rate(&mut self, hz: usize) -> HwResult {
        let opp = find(hz);
        if !self.powered {
            self.target = opp;
            return Ok(());
        }
        self.uv = self.gpu.uv()?;
        if self.uv == 0 {
            return Err(HwError::Io);
        }
        if opp.uv > self.uv {
            self.vgpu(opp.uv)?;
        }
        if self.io.ap.read32(C1)? & POS != opp.pos << 24
            || self.io.top.read32(MUX_CFG)? & (SEL | PDN) != PLL
        {
            self.parked(opp)?;
        } else {
            self.hop(opp.pcw())?;
        }
        if self.read_khz()? != opp.khz {
            return Err(HwError::Io);
        }
        self.target = opp;
        if opp.uv < self.uv {
            self.vgpu(opp.uv)?;
        }
        Ok(())
    }

    fn protect(&mut self, acquire: bool) -> HwResult {
        let order = if acquire {
            [0, 1, 2, 3, 4]
        } else {
            [2, 3, 4, 0, 1]
        };
        for idx in order {
            let &(set, clr, sta, mask) = FENCES.get(idx).ok_or(HwError::Invalid)?;
            self.io
                .infra
                .write32(if acquire { set } else { clr }, mask)?;
            if acquire {
                self.io
                    .infra
                    .poll_until(sta, mask, mask, 5, 1001, &mut self.delay)?;
            }
        }
        Ok(())
    }

    fn domain(&mut self, id: usize, on: bool) -> HwResult {
        if id >= DOMAINS {
            return Err(HwError::Invalid);
        }
        let reg = PWR + 4 * id;
        let mask = 1 << (2 + id);
        let want = if on { mask } else { 0 };
        self.io.spm.write32(0, 0x0b16_0001)?;
        if !on && id == 1 {
            self.protect(true)?;
        }
        let s = &mut self.io.spm;
        if on {
            s.update32(reg, ON, ON)?;
            s.update32(reg, ON2, ON2)?;
        } else {
            s.update32(reg, SRAM_PDN, SRAM_PDN)?;
            s.poll_until(reg, SRAM_ACK, SRAM_ACK, 5, 1001, &mut self.delay)?;
            for (bit, value) in [(ISO, ISO), (CLK_DIS, CLK_DIS), (RST, 0), (ON, 0), (ON2, 0)] {
                s.update32(reg, bit, value)?;
            }
        }
        for left in (0..=1000).rev() {
            if s.read32(STATUS)? & mask == want && s.read32(STATUS2)? & mask == want {
                break;
            }
            if left == 0 {
                return Err(HwError::Timeout);
            }
            self.delay.delay_us(5);
        }
        if on {
            for (bit, value) in [(CLK_DIS, 0), (ISO, 0), (RST, RST), (SRAM_PDN, 0)] {
                s.update32(reg, bit, value)?;
            }
            s.poll_until(reg, SRAM_ACK, 0, 5, 1001, &mut self.delay)?;
            if id == 1 {
                self.protect(false)?;
            }
        }
        Ok(())
    }

    fn gate(&mut self, gate: bool) -> HwResult {
        self.io.base.write32(if gate { 4 } else { 8 }, 1)?;
        self.io
            .base
            .poll_until(0, 1, u32::from(gate), 5, 1001, &mut self.delay)?;
        Ok(())
    }

    fn domains_on(&mut self, first: usize) -> HwResult {
        for id in first..DOMAINS {
            self.domain(id, true)?;
        }
        self.gate(false)?;
        let b = &mut self.io.base;
        b.update32(0x20, 15 << 22, 15 << 22)?;
        b.update32(0x2c, 15 << 12, 15 << 12)?;
        b.update32(0xb0, 3 << 9, 0)?;
        b.update32(0xb4, 1 << 4, 1 << 4)?;
        b.update32(0xb0, (1 << 19) | (1 << 8), 0)?;
        b.update32(0x24, 1, 1)
    }

    fn disable_rails(&mut self) -> HwResult {
        if (self.io.spm.read32(STATUS)? | self.io.spm.read32(STATUS2)?) & 0x1fc != 0 {
            return Err(HwError::Busy);
        }
        if self.gpu_on {
            self.gpu.disable()?;
            self.gpu_on = false;
            self.uv = 0;
        }
        if self.sram_on {
            self.sram.disable()?;
            self.sram_on = false;
        }
        Ok(())
    }

    fn prepare(&mut self) -> HwResult {
        if !self.sram_on {
            self.sram.set_uv(SRAM_UV)?;
            self.sram.enable()?;
            self.sram_on = true;
        }
        if self.sram.uv()? != SRAM_UV {
            return Err(HwError::Io);
        }
        self.vgpu(if self.first_boot {
            SRAM_UV
        } else {
            self.target.uv
        })?;
        if !self.gpu_on {
            self.gpu.enable()?;
            self.gpu_on = true;
        }
        if self.gpu.uv()? != self.uv {
            return Err(HwError::Io);
        }
        self.mux(PARK)
    }

    fn start(&mut self) -> HwResult {
        if let Err(err) = self.prepare() {
            if self.gpu_on || self.gpu.enabled() == Ok(false) {
                let _ = self.disable_rails();
            }
            return Err(err);
        }
        self.pll_power(true)?;
        self.init_hopper()?;
        // Partial domain handshakes retain the PLL and both supplies.
        self.domains_on(0)?;
        let finish = self.parked(self.target).and_then(|()| {
            if self.uv != self.target.uv {
                self.vgpu(self.target.uv)?;
            }
            self.io.base.write32(0x130, 3)
        });
        if let Err(err) = finish {
            self.stop()?;
            return Err(err);
        }
        self.powered = true;
        self.first_boot = false;
        Ok(())
    }

    fn stop(&mut self) -> HwResult {
        let q = self.io.base.read32(0xb4)?;
        let debug = self.io.base.read32(0x170)?;
        self.io.base.write32(0xb4, 1)?;
        self.io.base.write32(0x170, 3)?;
        let mut first = DOMAINS;
        let idle = self
            .io
            .base
            .poll_until(0x178, 4, 4, 5, 1001, &mut self.delay);
        let result = idle.and_then(|_| {
            self.gate(true)?;
            for id in (0..DOMAINS).rev() {
                first = id;
                self.domain(id, false)?;
            }
            Ok(())
        });
        if let Err(err) = result {
            if idle.is_ok() {
                if self.domains_on(first).is_err() {
                    self.powered = false;
                    return Err(HwError::Io);
                }
                self.io.base.write32(0x130, 3)?;
            }
            self.io.base.write32(0xb4, q)?;
            self.io.base.write32(0x170, debug)?;
            return Err(err);
        }
        self.powered = false;
        // PDN is active-high: gate hf_fmfg_ck before touching MFGPLL.
        HF_FMFG_CK.gate(&mut self.io.top)?;
        self.io.top.write32(MUX_UPDATE, UPDATE)?;
        self.pll_power(false)?;
        self.disable_rails()
    }

    /// Acquire one runtime reference.
    pub fn power_on(&mut self) -> HwResult {
        if !self.powered {
            self.start()?;
        }
        self.users = self.users.checked_add(1).ok_or(HwError::Range)?;
        Ok(())
    }

    /// Stop only on the last reference.
    pub fn power_off(&mut self) -> HwResult {
        self.users = self.users.checked_sub(1).ok_or(HwError::Invalid)?;
        if self.users == 0 {
            self.stop()?;
        }
        Ok(())
    }

    /// Quiesce the bound provider before its mappings go away.
    pub fn shutdown(&mut self) -> HwResult {
        if self.powered {
            self.stop()?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{Access::*, MockDelay, MockMmio};
    use std::{cell::RefCell, rc::Rc, vec::Vec};

    type Log = Rc<RefCell<Vec<(&'static str, usize, u32)>>>;
    struct Bank(&'static str, MockMmio, Log);

    // Model W1S/W1C and the hardware acknowledgements. Keep a cross-bank
    // write trace in addition to the raw access log for each window.
    impl Mmio for Bank {
        fn read32(&mut self, off: usize) -> HwResult<u32> {
            self.1.read32(off)
        }
        fn write32(&mut self, off: usize, val: u32) -> HwResult {
            self.2.borrow_mut().push((self.0, off, val));
            self.1.write32(off, val)?;
            let regs = &mut self.1.regs;
            match (self.0, off) {
                ("top", 0x64) => *regs.entry(MUX_CFG).or_default() |= val,
                ("top", 0x68) => *regs.entry(MUX_CFG).or_default() &= !val,
                ("base", 4 | 8) => {
                    regs.insert(0, u32::from(off == 4));
                }
                ("spm", PWR..=0x320) => {
                    let mask = 1 << (2 + (off - PWR) / 4);
                    for (bit, sta) in [(ON, STATUS), (ON2, STATUS2)] {
                        let status = regs.entry(sta).or_default();
                        if val & bit != 0 {
                            *status |= mask;
                        } else {
                            *status &= !mask;
                        }
                    }
                    regs.insert(off, (val & !SRAM_ACK) | ((val & SRAM_PDN) << 4));
                }
                ("infra", _) => {
                    for (set, clr, sta, _) in FENCES {
                        if off == set {
                            *regs.entry(sta).or_default() |= val;
                        }
                        if off == clr {
                            *regs.entry(sta).or_default() &= !val;
                        }
                    }
                }
                _ => {}
            }
            Ok(())
        }
    }

    struct Rail(&'static str, u32, bool, Log);
    impl Supply for Rail {
        fn set_uv(&mut self, uv: u32) -> HwResult {
            self.3.borrow_mut().push((self.0, 0, uv));
            self.1 = uv;
            Ok(())
        }
        fn uv(&mut self) -> HwResult<u32> {
            Ok(self.1)
        }
        fn enable(&mut self) -> HwResult {
            assert!(!self.2);
            self.2 = true;
            Ok(())
        }
        fn disable(&mut self) -> HwResult {
            self.3.borrow_mut().push((self.0, 1, 0));
            assert!(self.2);
            self.2 = false;
            Ok(())
        }
        fn enabled(&mut self) -> HwResult<bool> {
            Ok(self.2)
        }
    }

    fn provider() -> Mfg<Bank, Rail, MockDelay> {
        let log = Log::default();
        let bank = |name| Bank(name, MockMmio::default(), log.clone());
        let mut io = Banks {
            base: bank("base"),
            spm: bank("spm"),
            infra: bank("infra"),
            top: bank("top"),
            ap: bank("ap"),
            fh: bank("fh"),
        };
        io.base.1.regs.insert(0x178, 4);
        Mfg::new(
            io,
            Rail("gpu", 0, false, log.clone()),
            Rail("sram", 0, false, log),
            MockDelay::default(),
        )
    }

    #[test]
    fn same_divider_hop_enables_hp_and_verifies_live_mon_not_stale_con1() {
        let mut m = provider();
        m.power_on().unwrap();
        m.io.fh.1.regs.insert(0, 0x100);
        let stale = m.io.ap.1.regs[&C1];
        let dds = OPPS[1].pcw();
        m.io.fh.1.script(MON, [Ok(0), Ok(dds), Ok(dds)]);
        m.io.fh.2.borrow_mut().clear();
        m.set_rate(370000000).unwrap();
        assert_eq!(m.live(), (370000, 556250));
        assert_eq!(m.io.ap.1.regs[&C1], stale);
        assert_eq!(
            *m.io.fh.2.borrow(),
            [
                ("gpu", 0, 556250),
                ("fh", DVFS, 0),
                ("fh", DDS, stale & PCW | TRIGGER),
                ("fh", CFG, 5),
                ("fh", 0, 0x140),
                ("fh", DVFS, dds | TRIGGER)
            ]
        );
        assert_eq!(m.io.fh.1.log.last(), Some(&Read(MON, Ok(dds))));
        m.io.fh.1.regs.insert(MON, stale & PCW);
        m.io.fh.2.borrow_mut().clear();
        m.set_rate(350000000).unwrap();
        assert_eq!(
            *m.io.fh.2.borrow(),
            [("fh", DVFS, (stale & PCW) | TRIGGER), ("gpu", 0, 550000)]
        );
    }

    #[test]
    fn hop_timeout_does_not_publish_target_or_drop_voltage() {
        let mut m = provider();
        m.set_rate(836000000).unwrap();
        assert_eq!(m.live(), (0, 0));
        m.power_on().unwrap();
        let start = m.delay.elapsed_us;
        assert_eq!(m.set_rate(410000000), Err(HwError::Timeout));
        assert_eq!(m.delay.elapsed_us - start, 10000);
        assert_eq!(m.live(), (836000, 662500));
    }

    #[test]
    fn divider_change_parks_then_relinquishes_hopper_then_programs_pcw() {
        let mut m = provider();
        m.power_on().unwrap();
        m.io.fh.1.regs.extend([(0, ID), (MON, OPPS[0].pcw())]);
        m.io.top.2.borrow_mut().clear();
        let start = m.delay.elapsed_us;
        m.set_rate(390000000).unwrap();
        assert_eq!(m.live(), (390000, 556250));
        assert_eq!(m.delay.elapsed_us - start, 22);
        assert_eq!(
            *m.io.top.2.borrow(),
            [
                ("gpu", 0, 556250),
                ("top", 0x68, 0x8300),
                ("top", 0x64, 0x300),
                ("top", 4, UPDATE),
                ("fh", 0, 0),
                ("fh", CFG, 0),
                ("ap", C1, TRIGGER | (2 << 24) | OPPS[2].pcw()),
                ("top", 0x68, 0x8300),
                ("top", 0x64, 0x100),
                ("top", 4, UPDATE)
            ]
        );
    }

    #[test]
    fn active_high_gate_preserves_mux_parent() {
        let mut m = provider();
        let top = &mut m.io.top;
        top.1.regs.insert(MUX_CFG, PLL);
        HF_FMFG_CK.gate(top).unwrap();
        assert_eq!(top.read32(MUX_CFG), Ok(PLL | PDN));
        HF_FMFG_CK.ungate(top).unwrap();
        assert_eq!(top.read32(MUX_CFG), Ok(PLL));
        assert_eq!(*top.2.borrow(), [("top", 0x64, PDN), ("top", 0x68, PDN)]);
    }

    #[test]
    fn stop_gates_with_mux_set_before_pll_and_supply_shutdown() {
        let mut m = provider();
        m.power_on().unwrap();
        m.power_on().unwrap();
        m.io.top.2.borrow_mut().clear();
        m.power_off().unwrap();
        assert!(m.io.top.2.borrow().is_empty());
        m.power_off().unwrap();
        let writes = m.io.top.2.borrow();
        assert!(!writes.iter().any(|&(b, o, _)| b == "top" && o == 0x68));
        assert!(writes.ends_with(&[
            ("top", 0x64, 1 << 15),
            ("top", 4, 1 << 21),
            ("fh", 0, 0),
            ("ap", C0, 0),
            ("ap", C3, 3),
            ("ap", C3, 2),
            ("gpu", 1, 0),
            ("sram", 1, 0)
        ]));
        drop(writes);
        assert_eq!(m.live(), (0, 0));
        assert_eq!(m.power_off(), Err(HwError::Invalid));
    }

    #[test]
    fn seven_islands_with_mfg1_fences_and_exact_sram_edges() {
        let mut m = provider();
        m.power_on().unwrap();
        assert_eq!(m.io.spm.1.regs[&STATUS], 0x1fc);
        assert_eq!(m.io.spm.1.regs[&STATUS2], 0x1fc);
        m.power_off().unwrap();
        let writes = m.io.spm.2.borrow();
        let domains: Vec<_> = writes
            .iter()
            .filter(|&&(b, o, _)| b == "spm" && o != 0)
            .map(|&(_, o, v)| (o, v))
            .collect();
        let mut expected = Vec::new();
        for i in 0..7 {
            expected.extend([4, 12, 12, 12, 13, 13].map(|v| (0x308 + 4 * i, v)));
        }
        for i in (0..7).rev() {
            expected.extend(
                [0x10d, 0x110f, 0x111f, 0x111e, 0x111a, 0x1112].map(|v| (0x308 + 4 * i, v)),
            );
        }
        assert_eq!(domains, expected);
        let fences: Vec<_> = writes
            .iter()
            .filter(|&&(b, _, _)| b == "infra")
            .map(|&(_, o, v)| (o, v))
            .collect();
        assert_eq!(
            fences,
            [
                (0x2a4, 3 << 21),
                (0x718, 128),
                (0xbbc, 0xa0000),
                (0x2ac, 7 << 19),
                (0x718, 96),
                (0x2a8, 7 << 19),
                (0x714, 96),
                (0x2a0, 3 << 21),
                (0x714, 128),
                (0xbb8, 0xa0000)
            ]
        );
        assert_eq!(m.io.spm.1.regs[&STATUS2], 0);
    }

    #[test]
    fn bus_timeout_recovers_domains_and_keeps_power() {
        let mut m = provider();
        m.power_on().unwrap();
        m.io.infra
            .1
            .script(0x258, core::iter::repeat_n(Ok(0), 1001));
        assert_eq!(m.power_off(), Err(HwError::Timeout));
        assert_eq!(m.live(), (350000, 550000));
        assert!(m.gpu.2 && m.sram.2);
        assert_eq!(m.io.spm.1.regs[&STATUS], 0x1fc);
        assert_eq!(m.io.top.1.regs[&MUX_CFG], PLL);
        m.power_on().unwrap();
        m.power_off().unwrap();
    }

    #[test]
    fn all_stock_opps_round_trip_and_rate_clamps() {
        let mut m = provider();
        assert_eq!(round_rate(0), 350000000);
        assert_eq!(round_rate(usize::MAX), 836000000);
        assert_eq!(round_rate(370000500), 390000000);
        m.io.ap.1.regs.insert(C0, 1);
        for opp in OPPS {
            m.io.ap.1.regs.insert(C1, (opp.pos << 24) | opp.pcw());
            assert_eq!(m.read_khz(), Ok(opp.khz));
            assert_eq!(round_rate(opp.khz as usize * 1000), opp.khz as usize * 1000);
        }
    }
}
