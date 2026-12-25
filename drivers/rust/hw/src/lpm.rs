// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 low-power handoff, suspend sequencing and board thermistors.
#![forbid(unsafe_code)]

use crate::hw_traits::{Delay, HwError, HwResult, Mmio, Smc};

const CG0_SET: usize = 0x80;
const CG1_SET: usize = 0x88;
const INFRA_CG2_SET: usize = 0xa4;
const AUXADC: u32 = 1 << 10;
const GCE2: u32 = 1 << 9;
const UNUSED2: u32 = (1 << 9) | (1 << 10) | (1 << 25);

const LPM_CONTROL: u32 = 0xc200_0507;
const MAGIC: u32 = 0xda00_0000;
const SPM_DBG: u32 = MAGIC | (1 << 16);
const CPU_PM_LP: u32 = MAGIC | (3 << 16);
const SET: u32 = 1;
const CLR: u32 = 2;
const GET: u32 = 4;
const PUSH: u32 = 8;
const SUBMIT: u32 = 32;

fn smc(s: &mut impl Smc, id: u32, act: u32, a: u32, b: u32) -> HwResult<u32> {
    let args = [id.into(), act.into(), a.into(), b.into(), 0, 0, 0];
    Ok(s.call(LPM_CONTROL, args)?[0] as u32)
}

/// Program both EMI channels and query ATF before handing power control to MCUPM.
/// Returns (firmware task status, ATF MCUSYS status).
pub fn dcm_mcupm(
    infra: &mut impl Mmio,
    emi: &mut [impl Mmio; 2],
    mbox: &mut impl Mmio,
    atf: &mut impl Smc,
) -> HwResult<(u32, u32)> {
    infra.update32(0x70, 1, 1)?;
    infra.update32(0x74, 0xa000_0001, 0xa000_0001)?;
    infra.update32(0xa0, 0xf, 0)?;
    infra.update32(0xa30, 1, 1)?;
    for bank in emi {
        bank.update32(0x60, 0xff00_0000, 0)?;
        bank.update32(0x68, 0xff00_0000, 0)?;
    }
    let status = smc(atf, MAGIC, GET, 1, 0)?;
    let task = mbox.read32(0x20)?;
    if task != 0 {
        mbox.write32(0x1c, 2)?; // ARMPLL_OFF
        mbox.write32(0x18, 2)?; // BUCK_OFF
        mbox.write32(0x10, 0xf)?;
        mbox.write32(0, 1)?;
        mbox.read32(0)?; // Drain AP_READY before leaving probe.
    }
    // W1S only. AXIMEM DCM at 0xa30 is independent of CG2.
    infra.write32(CG0_SET, 0x03af_8000)?;
    infra.write32(CG1_SET, (1 << 9) | (1 << 11) | (1 << 16) | AUXADC)?;
    infra.write32(INFRA_CG2_SET, UNUSED2)?;
    infra.write32(0xc0, 3 << 30)?;
    Ok((task, status))
}

/// Submit DT (hardware IRQ, category, source) entries to both ATF interfaces.
pub fn irq_remain(s: &mut impl Smc, entries: &[[u32; 3]]) -> HwResult {
    if entries.is_empty() {
        return Ok(());
    }
    let count = u32::try_from(entries.len()).map_err(|_| HwError::Range)?;
    smc(s, MAGIC | 2, count, 0, 0)?;
    smc(s, CPU_PM_LP | 1, SET, count, 0)?;
    for &[irq, cat, src] in entries {
        smc(s, MAGIC | 3, irq, cat, src)?;
        smc(s, CPU_PM_LP | 3, SET, irq, 0)?;
        smc(s, CPU_PM_LP | 4, SET, cat, 0)?;
        smc(s, CPU_PM_LP | 5, SET, src, 0)?;
        smc(s, CPU_PM_LP | 2, PUSH, 0, 0)?;
    }
    smc(s, MAGIC | 4, 0, 0, 0)?;
    smc(s, CPU_PM_LP | 2, SUBMIT, 0, 0)?;
    Ok(())
}

/// Apply one parsed resource-ctrl DT entry.
pub fn resource(s: &mut impl Smc, id: u32, value: u32) -> HwResult {
    smc(s, SPM_DBG | 17, SET, id, value).map(|_| ())
}

/// Apply one parsed constraints DT entry.
pub fn constraint(s: &mut impl Smc, id: u32, value: u32) -> HwResult {
    smc(s, SPM_DBG | 18, if value == 0 { CLR } else { SET }, id, 0).map(|_| ())
}

const STATUS: usize = 0x16c;
const STATUS2: usize = 0x170;
const MDP_PWR: usize = 0x34c;
const RST_B: u32 = 1;
const ISO: u32 = 2;
const ON: u32 = 4;
const ON_2ND: u32 = 8;
const CLK_DIS: u32 = 16;
const SRAM_PDN: u32 = 1 << 8;
const SRAM_ACK: u32 = 1 << 12;
const MDP: u32 = 1 << 19;
const MM_ACTIVE: u32 = (0x1ff << 12) | (1 << 23);
const MM_NON_MDP_MTCMOS_MASK: u32 = MM_ACTIVE & !MDP;
const TRIES: u32 = 4001; // 20 ms at 5 us, including the final sample.

#[derive(Clone, Copy)]
struct Fence {
    set: usize,
    clr: usize,
    ack: usize,
}

const PROT: Fence = Fence {
    set: 0x2a0,
    clr: 0x2a4,
    ack: 0x228,
};
const MM: Fence = Fence {
    set: 0x2d4,
    clr: 0x2d8,
    ack: 0x2ec,
};
const MM2: Fence = Fence {
    set: 0xdcc,
    clr: 0xdd0,
    ack: 0xdd8,
};
const SUB: Fence = Fence {
    set: 0xbb8,
    clr: 0xbbc,
    ack: 0xbc4,
};
const S1_0: u32 = 1 << 10;
const S1_1: u32 = 0x5044_0154;
const S1_2: u32 = 0x155;
const S2_0: u32 = 1 << 23;
const S2_1: u32 = 0xa088_02a8;
const S2_2: u32 = 0xa82;
const S2_3: u32 = 1 << 20;
const FENCES: [Fence; 7] = [PROT, MM, MM2, PROT, MM, MM2, SUB];

/// Track only the bits newly acquired by this MDP transaction. The complete
/// masks (including bits held by DISP/VDEC/VENC) must still acknowledge.
#[derive(Default)]
struct MdpController {
    owned: [u32; 7],
    isolated: bool,
}

impl MdpController {
    fn acquire(&mut self, infra: &mut impl Mmio, delay: &mut impl Delay) -> HwResult {
        let en = infra.read32(0x220)?;
        let mm = infra.read32(0x2d0)?;
        let mm2 = infra.read32(0xdc8)?;
        let sub = infra.read32(0xbb4)?;
        let steps = [
            (S1_0, en),
            (S1_1, mm),
            (S1_2, mm2),
            (S2_0, en | S1_0),
            (S2_1, mm | S1_1),
            (S2_2, mm2 | S1_2),
            (S2_3, sub),
        ];
        for ((owned, f), (mask, old)) in self.owned.iter_mut().zip(FENCES).zip(steps) {
            *owned = mask & !old;
            if *owned != 0 {
                infra.write32(f.set, *owned)?;
            }
            infra.poll_until(f.ack, mask, mask, 5, TRIES, delay)?;
        }
        Ok(())
    }

    fn release(&mut self, infra: &mut impl Mmio, rollback: bool) -> HwResult {
        let order = if rollback {
            [6, 5, 4, 3, 2, 1, 0]
        } else {
            [3, 4, 5, 6, 0, 1, 2]
        };
        for i in order {
            if self.owned[i] != 0 {
                infra.write32(FENCES[i].clr, self.owned[i])?;
                self.owned[i] = 0;
            }
        }
        self.isolated = false;
        Ok(())
    }

    fn power_ack(spm: &mut impl Mmio, want: u32, delay: &mut impl Delay) -> HwResult {
        for left in (0..TRIES).rev() {
            if spm.read32(STATUS)? & MDP == want && spm.read32(STATUS2)? & MDP == want {
                return Ok(());
            }
            if left != 0 {
                delay.delay_us(5);
            }
        }
        Err(HwError::Timeout)
    }

    fn mdp_off(
        &mut self,
        spm: &mut impl Mmio,
        infra: &mut impl Mmio,
        delay: &mut impl Delay,
    ) -> HwResult {
        spm.write32(0, 0x0b16_0001)?;
        self.isolated = true;
        if let Err(err) = self.acquire(infra, delay) {
            self.release(infra, true)?;
            return Err(err);
        }
        spm.update32(MDP_PWR, SRAM_PDN, SRAM_PDN)?;
        if let Err(err) = spm.poll_until(MDP_PWR, SRAM_ACK, SRAM_ACK, 5, TRIES, delay) {
            spm.update32(MDP_PWR, SRAM_PDN, 0)?;
            // Failed recovery must leave the bus isolated for resume.
            spm.poll_until(MDP_PWR, SRAM_ACK, 0, 5, TRIES, delay)?;
            self.release(infra, true)?;
            return Err(err);
        }
        for (bit, val) in [
            (ISO, ISO),
            (CLK_DIS, CLK_DIS),
            (RST_B, 0),
            (ON, 0),
            (ON_2ND, 0),
        ] {
            spm.update32(MDP_PWR, bit, val)?;
        }
        Self::power_ack(spm, 0, delay)
    }

    fn mdp_on(
        &mut self,
        spm: &mut impl Mmio,
        infra: &mut impl Mmio,
        mdp: &mut impl Mmio,
        delay: &mut impl Delay,
    ) -> HwResult {
        if !self.isolated {
            return Ok(());
        }
        spm.write32(0, 0x0b16_0001)?;
        spm.update32(MDP_PWR, ON, ON)?;
        spm.update32(MDP_PWR, ON_2ND, ON_2ND)?;
        Self::power_ack(spm, MDP, delay)?;
        for (bit, val) in [(CLK_DIS, 0), (ISO, 0), (RST_B, RST_B), (SRAM_PDN, 0)] {
            spm.update32(MDP_PWR, bit, val)?;
        }
        spm.poll_until(MDP_PWR, SRAM_ACK, 0, 5, TRIES, delay)?;
        self.release(infra, false)?;
        mdp.write32(0x118, 0x1112)
    }
}

const PLL_RSTB: u32 = 1 << 23;
// CON0, CON3, optional reset bit, saved-state bit. Restore in reverse order.
const PLLS: [(usize, usize, u32, u8); 3] = [
    (0x350, 0x35c, 0, 1),
    (0x380, 0x38c, 0, 2),
    (0x360, 0x36c, PLL_RSTB, 4),
];

struct PllBank<M>(M);

impl<M: Mmio> PllBank<M> {
    fn pll_off(&mut self, c0: usize, c3: usize, rst: u32) -> HwResult<bool> {
        let mut val = self.0.read32(c0)?;
        if val & 1 == 0 {
            return Ok(false);
        }
        if rst != 0 {
            val &= !rst;
            self.0.write32(c0, val)?;
        }
        self.0.write32(c0, val & !1)?;
        let iso = self.0.read32(c3)? | 2;
        self.0.write32(c3, iso)?;
        self.0.write32(c3, iso & !1)?;
        Ok(true)
    }

    fn pll_on(&mut self, c0: usize, c3: usize, rst: u32, delay: &mut impl Delay) -> HwResult {
        let power = self.0.read32(c3)? | 1;
        self.0.write32(c3, power)?;
        delay.delay_us(1);
        self.0.write32(c3, power & !2)?;
        delay.delay_us(1);
        let en = self.0.read32(c0)? | 1;
        self.0.write32(c0, en)?;
        delay.delay_us(20);
        if rst != 0 {
            self.0.write32(c0, en | rst)?;
        }
        Ok(())
    }
}

/// Channel order on the Chopin board.
pub const NTC_NAMES: [&core::ffi::CStr; 6] = [
    c"mtktsAP",
    c"mtktsbtsmdpa",
    c"mtktsbtsnrpa",
    c"quiet_therm",
    c"charger_therm",
    c"lcd_therm",
];

// NCP15WF104F03RC, ohms at -40..125 C in 5 C steps.
const NTC: [i64; 34] = [
    4397119, 3088599, 2197225, 1581881, 1151037, 846579, 628988, 471632, 357012, 272500, 209710,
    162651, 127080, 100000, 79222, 63167, 50677, 40904, 33195, 27091, 22224, 18322, 15184, 12635,
    10566, 8873, 7481, 6337, 5384, 4594, 3934, 3380, 2916, 2522,
];

fn ntc_mc(ohms: i64) -> i32 {
    if ohms >= NTC[0] {
        return -40000;
    }
    let mut temp = -40000i32;
    for pair in NTC.windows(2) {
        let (cold, hot) = (pair[0], pair[1]);
        if ohms >= hot {
            // The table is strictly decreasing. Use checked native division
            // so a malformed knot cannot introduce a kernel panic path.
            let delta = cold
                .saturating_sub(ohms)
                .saturating_mul(5000)
                .checked_div(cold.saturating_sub(hot))
                .unwrap_or(0);
            return temp.saturating_add(delta as i32);
        }
        temp += 5000;
    }
    temp
}

/// AUXADC conversions are serialized by the caller, including clock gating.
pub struct AuxAdcNtc<M> {
    /// AUXADC register window.
    pub adc: M,
    /// INFRACFG_AO W1S/W1C clock gates.
    pub infra: M,
}

impl<M: Mmio> AuxAdcNtc<M> {
    fn convert(&mut self, ch: u8, delay: &mut impl Delay) -> HwResult<i32> {
        const PDN_EN: u32 = 1 << 14;
        const RDY: u32 = 1 << 12;
        let misc = self.adc.read32(0x94)?;
        if misc & PDN_EN == 0 {
            self.adc.write32(0x94, misc | PDN_EN)?;
            delay.delay_us(250);
        }
        let dat = 0x14 + 4 * usize::from(ch);
        let con = self.adc.read32(4)?;
        self.adc.write32(4, con & !(1 << ch))?;
        self.adc.poll_until(dat, RDY, 0, 10, 501, delay)?;
        self.adc.write32(4, con | (1 << ch))?;
        delay.delay_us(30);
        let raw = self.adc.poll_until(dat, RDY, RDY, 10, 501, delay)? & 0xfff;
        let mv = (i64::from(raw) * 1500) >> 12;
        if !(11..1790).contains(&mv) {
            return Err(HwError::Range);
        }
        Ok(ntc_mc(100000 * mv / (1800 - mv)))
    }

    /// Read millidegrees Celsius. Re-gate the ADC on both timeout paths.
    pub fn read_mc(&mut self, ch: u8, delay: &mut impl Delay) -> HwResult<i32> {
        if ch >= 16 {
            return Err(HwError::Invalid);
        }
        self.infra.write32(0x8c, AUXADC)?;
        let result = self.convert(ch, delay);
        self.infra.write32(CG1_SET, AUXADC)?;
        result
    }
}

/// Last SPM snapshot and cumulative counters, in 32 kHz ticks.
#[derive(Default, Clone, Copy)]
pub struct Stats {
    /// All resume callbacks, including shallow wakes.
    pub suspends: u64,
    /// Resumes with a fresh PCM duration.
    pub sleeps: u64,
    /// Accumulated PCM durations.
    pub sleep_32k: u64,
    /// Accumulated crystal-off durations.
    pub off26m_32k: u64,
    /// Wake event, raw status, debug latches, duration, 26M-off, requests 0/1/4 and SRC_REQ.
    pub wake: [u32; 10],
    /// ATF condition blocker.
    pub blk: u32,
    /// Per-clock blocker details.
    pub cg: [u32; 8],
    /// PLLs disabled by this suspend, captured before restoring them.
    pub plls: u8,
}

const TIMER: usize = 0x640;

/// Noirq-only state. The shell publishes completed stats separately to sysfs.
pub struct Spm<M> {
    spm: M,
    infra: M,
    mdpsys: M,
    bank: PllBank<M>,
    mdp: MdpController,
    managed: bool,
    prev: u32,
    stats: Stats,
    /// OR of both status registers before MDP shutdown.
    pub pwr: u32,
    /// GCE2 gated by this suspend.
    pub gce2: bool,
    /// Bit 0 MSDC, bit 1 TVD, bit 2 MM.
    pub plls: u8,
}

impl<M: Mmio> Spm<M> {
    /// `managed` means GCE-M owns the GCE2 clock.
    pub fn new(spm: M, infra: M, mdpsys: M, apmixed: M, managed: bool) -> Self {
        Self {
            spm,
            infra,
            mdpsys,
            bank: PllBank(apmixed),
            mdp: MdpController::default(),
            managed,
            prev: 0,
            stats: Stats::default(),
            pwr: 0,
            gce2: false,
            plls: 0,
        }
    }

    /// True if MDP must be restored, including after an incomplete power-off.
    pub fn mdp_isolated(&self) -> bool {
        self.mdp.isolated
    }

    /// Best-effort power saving. A failed MDP shutdown still permits MSDCPLL off.
    pub fn suspend_noirq(&mut self, delay: &mut impl Delay) -> HwResult {
        self.prev = self.spm.read32(TIMER)?;
        if !self.managed && self.infra.read32(0x90)? & GCE2 == 0 {
            self.infra.write32(CG0_SET, GCE2)?;
            self.gce2 = true;
        }
        let a = self.spm.read32(STATUS)?;
        let b = self.spm.read32(STATUS2)?;
        self.pwr = a | b;
        let mut result = Ok(());
        if !self.mdp.isolated && self.pwr & MM_NON_MDP_MTCMOS_MASK == 0 && a & b & MDP != 0 {
            result = self.mdp.mdp_off(&mut self.spm, &mut self.infra, delay);
        }
        for (c0, c3, rst, bit) in PLLS {
            if bit == 2 && (self.spm.read32(STATUS)? | self.spm.read32(STATUS2)?) & MM_ACTIVE != 0 {
                break;
            }
            if self.bank.pll_off(c0, c3, rst)? {
                self.plls |= bit;
            }
        }
        result
    }

    /// Restore clocks before MDP, then collect ATF and PCM diagnostics.
    /// Return the MDP result separately so an isolated domain never hides a wake.
    pub fn resume_noirq(
        &mut self,
        delay: &mut impl Delay,
        atf: &mut impl Smc,
    ) -> HwResult<(Stats, HwResult)> {
        self.stats.plls = self.plls;
        for (c0, c3, rst, bit) in PLLS.into_iter().rev() {
            if self.plls & bit != 0 {
                self.bank.pll_on(c0, c3, rst, delay)?;
                self.plls &= !bit;
            }
        }
        let mdp = self
            .mdp
            .mdp_on(&mut self.spm, &mut self.infra, &mut self.mdpsys, delay);
        if self.gce2 {
            self.infra.write32(0x84, GCE2)?;
            self.gce2 = false;
        }
        let st = &mut self.stats;
        let offsets = [
            0x634, 0x138, 0x84c, 0x850, TIMER, 0x638, 0x114, 0x118, 0x12c, 0xb8,
        ];
        for (slot, off) in st.wake.iter_mut().zip(offsets) {
            *slot = self.spm.read32(off)?;
        }
        st.blk = smc(atf, SPM_DBG | 8, GET, 0, 0)?;
        for (i, slot) in st.cg.iter_mut().enumerate() {
            *slot = smc(atf, SPM_DBG | 10, GET, 0, i as u32)?;
        }
        st.suspends = st.suspends.wrapping_add(1);
        // PCM reports a duration, not a free-running counter. Ignore stale samples.
        if st.wake[4] != self.prev {
            st.sleeps = st.sleeps.wrapping_add(1);
            st.sleep_32k = st.sleep_32k.wrapping_add(st.wake[4].into());
            st.off26m_32k = st.off26m_32k.wrapping_add(st.wake[5].into());
        }
        Ok((*st, mdp))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{Access::*, MockDelay, MockMmio, MockSmc};
    use std::{cell::RefCell, vec::Vec};

    fn smcs(n: usize) -> MockSmc {
        let mut atf = MockSmc::default();
        atf.replies
            .extend((0..n).map(|i| Ok([i as u64 + 1, 0, 0, 0])));
        atf
    }

    fn writes(m: &MockMmio) -> Vec<(usize, u32)> {
        m.log
            .iter()
            .filter_map(|a| match a {
                Write(o, v) => Some((*o, *v)),
                _ => None,
            })
            .collect()
    }

    #[test]
    fn dcm_symmetric_emi_all_gates_and_mbox_ready_or_idle() {
        for task in [0, 7] {
            let mut infra = MockMmio::default();
            infra
                .regs
                .extend([(0x70, 4), (0x74, 8), (0xa0, 0x5f), (0xa30, 2)]);
            let mut emi = [MockMmio::default(), MockMmio::default()];
            for bank in &mut emi {
                bank.regs.extend([(0x60, 0xfe12_3456), (0x68, 0x8100_0088)]);
            }
            let mut mbox = MockMmio::default();
            mbox.regs.insert(0x20, task);
            let mut atf = smcs(1);
            assert_eq!(
                dcm_mcupm(&mut infra, &mut emi, &mut mbox, &mut atf),
                Ok((task, 1))
            );
            assert_eq!(
                writes(&infra),
                [
                    (0x70, 5),
                    (0x74, 0xa000_0009),
                    (0xa0, 0x50),
                    (0xa30, 3),
                    (0x80, 0x03af_8000),
                    (0x88, 0x10e00),
                    (0xa4, 0x0200_0600),
                    (0xc0, 0xc000_0000)
                ]
            );
            for bank in emi {
                assert_eq!(writes(&bank), [(0x60, 0x123456), (0x68, 0x88)]);
            }
            assert_eq!(atf.log, [(0xc200_0507, [0xda00_0000, 4, 1, 0, 0, 0, 0])]);
            if task == 0 {
                assert_eq!(mbox.log, [Read(0x20, Ok(0))]);
            } else {
                assert_eq!(
                    mbox.log,
                    [
                        Read(0x20, Ok(7)),
                        Write(0x1c, 2),
                        Write(0x18, 2),
                        Write(0x10, 15),
                        Write(0, 1),
                        Read(0, Ok(1))
                    ]
                );
            }
        }
    }

    #[test]
    fn atf_only_submits_parsed_entries() {
        let mut s = smcs(12);
        irq_remain(&mut s, &[]).unwrap();
        assert!(s.log.is_empty());
        irq_remain(&mut s, &[[122, 3, 4]]).unwrap();
        resource(&mut s, 6, 5).unwrap();
        constraint(&mut s, 2, 0).unwrap();
        constraint(&mut s, 3, 1).unwrap();
        assert_eq!(s.log.len(), 12);
        assert_eq!(s.log[2].1, [0xda00_0003, 122, 3, 4, 0, 0, 0]);
        assert_eq!(s.log[8].1, [0xda03_0002, 32, 0, 0, 0, 0, 0]);
        assert_eq!(s.log[9].1, [0xda01_0011, 1, 6, 5, 0, 0, 0]);
        assert_eq!(s.log[10].1, [0xda01_0012, 2, 2, 0, 0, 0, 0]);
        assert_eq!(s.log[11].1, [0xda01_0012, 1, 3, 0, 0, 0, 0]);
    }

    fn device() -> Spm<MockMmio> {
        let mut spm = MockMmio::default();
        spm.regs
            .extend([(STATUS, MDP), (STATUS2, MDP), (MDP_PWR, 13)]);
        let mut infra = MockMmio::default();
        infra.regs.extend([
            (0x228, S1_0 | S2_0),
            (0x2ec, S1_1 | S2_1),
            (0xdd8, S1_2 | S2_2),
            (0xbc4, S2_3),
        ]);
        Spm::new(spm, infra, MockMmio::default(), MockMmio::default(), true)
    }

    #[test]
    fn mdp_both_statuses_and_other_mm_domains_veto_shutdown() {
        for (a, b) in [
            (MDP, 0),
            (0, MDP),
            (MDP, MDP | 1 << 23),
            (MDP | 1 << 12, MDP),
        ] {
            let mut d = device();
            d.spm.regs.extend([(STATUS, a), (STATUS2, b)]);
            d.bank.0.regs.extend([(0x350, 1), (0x380, 1), (0x360, 1)]);
            d.suspend_noirq(&mut MockDelay::default()).unwrap();
            assert!(writes(&d.infra).is_empty());
            assert_eq!(d.plls, 1);
        }
    }

    #[test]
    fn mdp_delta_masks_full_off_on_and_mdp_clock_restore() {
        let mut d = device();
        d.infra.regs.insert(0x2d0, (1 << 2) | (1 << 3));
        d.spm.script(MDP_PWR, [Ok(13), Ok(0x110d)]);
        for off in [STATUS, STATUS2] {
            d.spm.script(off, [Ok(MDP), Ok(0), Ok(0)]);
        }
        d.bank
            .0
            .regs
            .extend([(0x350, 1), (0x380, 1), (0x360, PLL_RSTB | 1)]);
        let mut delay = MockDelay::default();
        d.suspend_noirq(&mut delay).unwrap();
        assert!(d.mdp_isolated());
        assert_eq!(
            writes(&d.infra),
            [
                (0x2a0, S1_0),
                (0x2d4, S1_1 & !4),
                (0xdcc, S1_2),
                (0x2a0, S2_0),
                (0x2d4, S2_1 & !8),
                (0xdcc, S2_2),
                (0xbb8, S2_3)
            ]
        );
        assert_eq!(
            writes(&d.spm),
            [
                (0, 0x0b16_0001),
                (MDP_PWR, 0x10d),
                (MDP_PWR, 0x10f),
                (MDP_PWR, 0x11f),
                (MDP_PWR, 0x11e),
                (MDP_PWR, 0x11a),
                (MDP_PWR, 0x112)
            ]
        );
        d.infra.log.clear();
        d.spm.log.clear();
        let (stats, result) = d.resume_noirq(&mut delay, &mut smcs(9)).unwrap();
        result.unwrap();
        assert_eq!((stats.plls, d.plls, delay.elapsed_us), (7, 0, 66));
        assert_eq!(
            writes(&d.spm),
            [
                (0, 0x0b16_0001),
                (MDP_PWR, 0x116),
                (MDP_PWR, 0x11e),
                (MDP_PWR, 0x10e),
                (MDP_PWR, 0x10c),
                (MDP_PWR, 0x10d),
                (MDP_PWR, 13)
            ]
        );
        assert_eq!(
            writes(&d.infra),
            [
                (0x2a4, S2_0),
                (0x2d8, S2_1 & !8),
                (0xdd0, S2_2),
                (0xbbc, S2_3),
                (0x2a4, S1_0),
                (0x2d8, S1_1 & !4),
                (0xdd0, S1_2)
            ]
        );
        assert_eq!(writes(&d.mdpsys), [(0x118, 0x1112)]);
        assert!(!d.mdp_isolated());
    }

    #[test]
    fn mdp_each_missing_full_bus_ack_unwinds_only_owned_bits_in_reverse() {
        for (i, missing) in [S1_0, 4, S1_2, S2_0, S2_1, S2_2, S2_3]
            .into_iter()
            .enumerate()
        {
            let mut d = device();
            d.infra.regs.insert(0x2d0, 4);
            *d.infra.regs.get_mut(&FENCES[i].ack).unwrap() &= !missing;
            let mut delay = MockDelay::default();
            assert_eq!(d.suspend_noirq(&mut delay), Err(HwError::Timeout));
            let ops = writes(&d.infra);
            assert_eq!(ops.len(), 2 * (i + 1));
            for (&(set, v), &(clr, w)) in ops[..=i].iter().zip(ops.iter().rev()) {
                assert_eq!((set + 4, v), (clr, w));
                if set == 0x2d4 {
                    assert_eq!(v & 4, 0);
                }
            }
            assert_eq!(delay.elapsed_us, 20000);
            assert!(!d.mdp_isolated());
            assert_eq!(writes(&d.spm).len(), 1);
        }
    }

    #[test]
    fn sram_timeout_rolls_back_only_after_recovery_ack() {
        for stuck in [false, true] {
            let mut d = device();
            if stuck {
                d.spm.script(
                    MDP_PWR,
                    core::iter::repeat_n(Ok(13), TRIES as usize + 1).chain([Ok(SRAM_ACK | 13)]),
                );
            }
            assert_eq!(
                d.suspend_noirq(&mut MockDelay::default()),
                Err(HwError::Timeout)
            );
            assert_eq!(d.spm.regs[&MDP_PWR] & SRAM_PDN, 0);
            assert_eq!(d.mdp_isolated(), stuck);
            assert_eq!(writes(&d.infra).len(), if stuck { 7 } else { 14 });
        }
    }

    #[test]
    fn missing_power_ack_keeps_fences_until_both_statuses_recover() {
        let mut d = device();
        d.spm.script(MDP_PWR, [Ok(13), Ok(SRAM_ACK)]);
        let mut delay = MockDelay::default();
        assert_eq!(d.suspend_noirq(&mut delay), Err(HwError::Timeout));
        d.spm.regs.insert(STATUS2, 0);
        assert_eq!(
            d.resume_noirq(&mut delay, &mut smcs(9)).unwrap().1,
            Err(HwError::Timeout)
        );
        assert_eq!(writes(&d.infra).len(), 7);
        assert!(d.mdpsys.log.is_empty());
        d.spm.regs.insert(STATUS2, MDP);
        d.resume_noirq(&mut delay, &mut smcs(9)).unwrap().1.unwrap();
        assert_eq!(writes(&d.infra).len(), 14);
    }

    #[test]
    fn pll_edges_are_separated_by_both_one_us_delays_and_lock_time() {
        struct Trace<'a>(MockMmio, &'a RefCell<Vec<(usize, u32)>>);
        impl Mmio for Trace<'_> {
            fn read32(&mut self, o: usize) -> HwResult<u32> {
                self.0.read32(o)
            }
            fn write32(&mut self, o: usize, v: u32) -> HwResult {
                self.1.borrow_mut().push((o, v));
                self.0.write32(o, v)
            }
        }
        struct Wait<'a>(&'a RefCell<Vec<(usize, u32)>>);
        impl Delay for Wait<'_> {
            fn delay_us(&mut self, us: u32) {
                self.0.borrow_mut().push((0, us));
            }
        }
        let events = RefCell::default();
        let mut bank = PllBank(Trace(MockMmio::default(), &events));
        bank.0 .0.regs.extend([(0x360, PLL_RSTB | 1), (0x36c, 1)]);
        assert!(bank.pll_off(0x360, 0x36c, PLL_RSTB).unwrap());
        assert!(!bank.pll_off(0x360, 0x36c, PLL_RSTB).unwrap());
        bank.pll_on(0x360, 0x36c, PLL_RSTB, &mut Wait(&events))
            .unwrap();
        assert_eq!(
            events.into_inner(),
            [
                (0x360, 1),
                (0x360, 0),
                (0x36c, 3),
                (0x36c, 2),
                (0x36c, 3),
                (0, 1),
                (0x36c, 1),
                (0, 1),
                (0x360, 1),
                (0, 20),
                (0x360, PLL_RSTB | 1)
            ]
        );
    }

    #[test]
    fn ntc_every_knot_endpoints_and_midpoints() {
        for (i, r) in NTC.into_iter().enumerate() {
            assert_eq!(ntc_mc(r), -40000 + 5000 * i as i32);
        }
        assert_eq!(ntc_mc(i64::MAX), -40000);
        assert_eq!(ntc_mc(0), 125000);
        assert_eq!(ntc_mc((4397119 + 3088599) / 2), -37500);
        assert_eq!(ntc_mc(89611), 27500);
        assert_eq!(ntc_mc(2719), 122500);
    }

    #[test]
    fn auxadc_clear_then_convert_and_gate_on_success_range_or_timeout() {
        for (read, expected) in [
            (0x199a, Ok(25000)),
            (0x1000, Err(HwError::Range)),
            (0, Err(HwError::Timeout)),
        ] {
            let mut a = AuxAdcNtc {
                adc: MockMmio::default(),
                infra: MockMmio::default(),
            };
            a.adc.script(0x20, [Ok(0x1000), Ok(0), Ok(read)]);
            assert_eq!(a.read_mc(3, &mut MockDelay::default()), expected);
            assert_eq!(writes(&a.adc), [(0x94, 1 << 14), (4, 0), (4, 8)]);
            assert_eq!(writes(&a.infra), [(0x8c, 1024), (0x88, 1024)]);
        }
        let mut a = AuxAdcNtc {
            adc: MockMmio::default(),
            infra: MockMmio::default(),
        };
        a.adc.regs.extend([(0x94, 1 << 14), (0x14, 1 << 12)]);
        assert_eq!(
            a.read_mc(0, &mut MockDelay::default()),
            Err(HwError::Timeout)
        );
        assert_eq!(writes(&a.adc), [(4, 0)]);
        assert_eq!(writes(&a.infra), [(0x8c, 1024), (0x88, 1024)]);
    }

    #[test]
    fn spm_only_accumulates_fresh_pcm_durations_and_ungates_unmanaged_gce2() {
        let mut d = device();
        d.managed = false;
        d.spm.regs.insert(STATUS, 0);
        let mut delay = MockDelay::default();
        for (dur, off, count, total, crystal) in
            [(52, 31, 1, 52, 31), (52, 44, 1, 52, 31), (7, 6, 2, 59, 37)]
        {
            d.suspend_noirq(&mut delay).unwrap();
            d.spm.regs.extend([(TIMER, dur), (0x638, off)]);
            let (s, r) = d.resume_noirq(&mut delay, &mut smcs(9)).unwrap();
            r.unwrap();
            assert_eq!(
                (s.sleeps, s.sleep_32k, s.off26m_32k),
                (count, total, crystal)
            );
            assert_eq!(s.cg, [2, 3, 4, 5, 6, 7, 8, 9]);
        }
        assert_eq!(d.stats.suspends, 3);
        assert_eq!(writes(&d.infra), [(0x80, 512), (0x84, 512)].repeat(3));
    }
}
