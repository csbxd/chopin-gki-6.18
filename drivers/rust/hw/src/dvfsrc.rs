// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 LPDDR4X firmware handoff and AP bandwidth floor.
#![forbid(unsafe_code)]
use crate::hw_traits::{HwError, HwResult, Mmio, Smc};

const VCOREFS: u32 = 0xc2000226;
const SW_REQ3: usize = 0x00c;
const CURRENT: usize = 0xd44;
const MASK: u32 = 0x7070;

/// Effective MT/s by DRAMC index (fastest first).
pub const DDR: [u32; 8] = [4266, 3733, 3068, 2366, 1866, 1534, 1200, 800];

/// Decode the one-hot combined VCORE/DDR state, excluding transient values.
pub fn achieved_mt_s(current: u32) -> Option<u32> {
    if !current.is_power_of_two() {
        return None;
    }
    let index = match current.trailing_zeros() {
        0 => 0,
        1..=2 => 1,
        3..=4 => 2,
        5..=7 => 3,
        8..=11 => 4,
        12..=15 => 5,
        16..=19 => 6,
        20..=23 => 7,
        _ => return None,
    };
    Some(DDR[index])
}

// Ordered helio-dvfsrc-mt6893 programming, including staged mask and force.
const INIT: [(usize, u32); 80] = [
    (0xA60, 0x0000001E), /* DVFSRC_HRT_REQ_UNIT */
    (0x314, 0x00001965), /* DVFSRC_DEBOUNCE_TIME */
    (0x0F8, 0x0000001E), /* DVFSRC_TIMEOUT_NEXTREQ */
    (0x318, 0x001DC000), /* DVFSRC_LEVEL_MASK */
    (0x318, 0x00CCCC80), /* DVFSRC_LEVEL_MASK (MT6893 final) */
    (0xA34, 0x00000033), /* DVFSRC_DDR_QOS0 */
    (0xA38, 0x0000004C), /* DVFSRC_DDR_QOS1 */
    (0xA3C, 0x00000062), /* DVFSRC_DDR_QOS2 */
    (0xA40, 0x00000077), /* DVFSRC_DDR_QOS3 */
    (0xA44, 0x00000099), /* DVFSRC_DDR_QOS4 */
    (0xD18, 0x000000CC), /* DVFSRC_DDR_QOS5 */
    (0xD1C, 0x000000EE), /* DVFSRC_DDR_QOS6 */
    (0x100, 0x60547064), /* DVFSRC_LEVEL_LABEL_0_1 */
    (0x104, 0x50436053), /* DVFSRC_LEVEL_LABEL_2_3 */
    (0x108, 0x40335042), /* DVFSRC_LEVEL_LABEL_4_5 */
    (0x10C, 0x40314032), /* DVFSRC_LEVEL_LABEL_6_7 */
    (0x110, 0x30223023), /* DVFSRC_LEVEL_LABEL_8_9 */
    (0x114, 0x30203021), /* DVFSRC_LEVEL_LABEL_10_11 */
    (0x118, 0x20122013), /* DVFSRC_LEVEL_LABEL_12_13 */
    (0x11C, 0x20102011), /* DVFSRC_LEVEL_LABEL_14_15 */
    (0xD4C, 0x10021003), /* DVFSRC_LEVEL_LABEL_16_17 */
    (0xD50, 0x10001001), /* DVFSRC_LEVEL_LABEL_18_19 */
    (0xD54, 0x00120013), /* DVFSRC_LEVEL_LABEL_20_21 */
    (0xD58, 0x00100011), /* DVFSRC_LEVEL_LABEL_22_23 */
    (0x30C, 0x00000040), /* DVFSRC_MD_LATENCY_IMPROVE */
    (0xA64, 0x001AA1AA), /* DVSFRC_HRT_REQ_MD_URG */
    (0xA68, 0x00200802), /* DVFSRC_HRT_REQ_MD_BW_0 */
    (0xA6C, 0x00200802), /* DVFSRC_HRT_REQ_MD_BW_1 */
    (0xA70, 0x00200800), /* DVFSRC_HRT_REQ_MD_BW_2 */
    (0xA74, 0x00400802), /* DVFSRC_HRT_REQ_MD_BW_3 */
    (0xA78, 0x00601404), /* DVFSRC_HRT_REQ_MD_BW_4 */
    (0xA7C, 0x00D02C09), /* DVFSRC_HRT_REQ_MD_BW_5 */
    (0xA80, 0x00000012), /* DVFSRC_HRT_REQ_MD_BW_6 */
    (0xA84, 0x00000024), /* DVFSRC_HRT_REQ_MD_BW_7 */
    (0xAA8, 0x00000000), /* DVFSRC_HRT_REQ_MD_BW_8 */
    (0xAAC, 0x00000000), /* DVFSRC_HRT_REQ_MD_BW_9 */
    (0xAB0, 0x0006A800), /* DVFSRC_HRT_REQ_MD_BW_10 */
    (0xA88, 0x04B12C4B), /* DVFSRC_HRT1_REQ_MD_BW_0 */
    (0xA8C, 0x04B12C4B), /* DVFSRC_HRT1_REQ_MD_BW_1 */
    (0xA90, 0x04B12C00), /* DVFSRC_HRT1_REQ_MD_BW_2 */
    (0xA94, 0x04B12C4B), /* DVFSRC_HRT1_REQ_MD_BW_3 */
    (0xA98, 0x04B12C4B), /* DVFSRC_HRT1_REQ_MD_BW_4 */
    (0xA9C, 0x04B12C4B), /* DVFSRC_HRT1_REQ_MD_BW_5 */
    (0xAA0, 0x0000004B), /* DVFSRC_HRT1_REQ_MD_BW_6 */
    (0xAA4, 0x0000005C), /* DVFSRC_HRT1_REQ_MD_BW_7 */
    (0xAB4, 0x00000000), /* DVFSRC_HRT1_REQ_MD_BW_8 */
    (0xAB8, 0x00000000), /* DVFSRC_HRT1_REQ_MD_BW_9 */
    (0xABC, 0x0006A800), /* DVFSRC_HRT1_REQ_MD_BW_10 */
    (0x534, 0x40444440), /* DVFSRC_95MD_SCEN_BW0_T */
    (0x538, 0x43344444), /* DVFSRC_95MD_SCEN_BW1_T */
    (0x53C, 0x04300444), /* DVFSRC_95MD_SCEN_BW2_T */
    (0x540, 0x60000000), /* DVFSRC_95MD_SCEN_BW3_T */
    (0x524, 0x20222220), /* DVFSRC_95MD_SCEN_BW0 */
    (0x528, 0x22222222), /* DVFSRC_95MD_SCEN_BW1 */
    (0x52C, 0x02200222), /* DVFSRC_95MD_SCEN_BW2 */
    (0x530, 0x60000000), /* DVFSRC_95MD_SCEN_BW3 */
    (0x544, 0x00000006), /* DVFSRC_95MD_SCEN_BW4 */
    (0xA00, 0x00004321), /* DVFSRC_DDR_REQUEST */
    (0xA08, 0x00000765), /* DVFSRC_DDR_REQUEST3 */
    (0xAE0, 0x76543210), /* DVFSRC_DDR_ADD_REQUEST */
    (0xD74, 0x66543210), /* DVFSRC_EMI_ADD_REQUEST */
    (0xAC4, 0x77654321), /* DVFSRC_HRT_REQUEST */
    (0xA10, 0x54321000), /* DVFSRC_DDR_REQUEST5 */
    (0xA18, 0x76000000), /* DVFSRC_DDR_REQUEST7 */
    (0x308, 0x4C2D0000), /* DVFSRC_EMI_MON_DEBOUNCE_TIME */
    (0x078, 0x21110000), /* DVFSRC_VCORE_REQUEST4 */
    (0xD38, 0x3A543A54), /* DVFSRC_HRT_HIGH_3 */
    (0xAC8, 0x314C2306), /* DVFSRC_HRT_HIGH_2 */
    (0xACC, 0x1AD21700), /* DVFSRC_HRT_HIGH_1 */
    (0xAD0, 0x0E100960), /* DVFSRC_HRT_HIGH */
    (0xD3C, 0x3A533A53), /* DVFSRC_HRT_LOW_3 */
    (0xAD4, 0x314B2305), /* DVFSRC_HRT_LOW_2 */
    (0xAD8, 0x1AD116FF), /* DVFSRC_HRT_LOW_1 */
    (0xADC, 0x0E0F095F), /* DVFSRC_HRT_LOW */
    (0x0C8, 0x00000002), /* DVFSRC_INT_EN */
    (0x280, 0x0000407C), /* DVFSRC_QOS_EN */
    (0xD6C, 0x00000004), /* DVFSRC_CURRENT_FORCE */
    (0x000, 0x66F8404B), /* DVFSRC_BASIC_CONTROL */
    (0x000, 0x66F8014B), /* DVFSRC_BASIC_CONTROL */
    (0xD6C, 0x00000000), /* DVFSRC_CURRENT_FORCE */
];

#[derive(Clone, Copy, Default)]
struct Votes {
    suspended: bool,
    hal: Option<u8>,
    busy: bool,
}
impl Votes {
    fn fields(self) -> u32 {
        // Cover the missing SCP and display votes while awake. Only system
        // suspend (or removal) releases the AP floor for SPM.
        let (ddr, core) = if self.suspended {
            (0, 0)
        } else if self.busy || self.hal == Some(0) {
            (7, 4)
        } else {
            (6, 3)
        };
        (ddr << 12) | (core << 4)
    }
}

/// Only constructed after the firmware handshake and all ordered writes.
pub struct Dvfsrc<M> {
    io: M,
    votes: Votes,
    // Confirm a peak vote off the CPU transition path. One retry filters
    // ongoing firmware transitions and bounds any delayed work on failure.
    checks: u8,
}
impl<M: Mmio> Dvfsrc<M> {
    /// Program PWRAP, start firmware if necessary and install the boot vote.
    pub fn start(mut io: M, fw: &mut impl Smc) -> HwResult<Self> {
        let mut call = |cmd, a, b| {
            let [status, ..] = fw.call(VCOREFS, [cmd, a, b, 0, 0, 0, 0])?;
            if (status as i32) < 0 {
                return Err(HwError::Io);
            }
            Ok(status)
        };
        for (i, val) in [0x38, 0x34, 0x28, 0x20, 0x1c].into_iter().enumerate() {
            call(3, 16 + i as u64, val)?;
        }
        if call(5, 0, 0)? == 0 {
            call(0, 0, 0)?;
            call(1, 1 << 10, 0)?;
        }
        let reserved = io.read32(0x610)?;
        io.write32(0x310, if reserved & (1 << 28) != 0 { 14 } else { 6 })?;
        for &(reg, val) in &INIT {
            io.write32(reg, val)?;
        }
        let votes = Votes::default();
        io.update32(SW_REQ3, MASK, votes.fields())?;
        Ok(Self {
            io,
            votes,
            checks: 0,
        })
    }
    fn update(&mut self, next: Votes) -> HwResult {
        if self.votes.fields() != next.fields() {
            self.io.update32(SW_REQ3, MASK, next.fields())?;
            self.checks = if next.fields() == 0x7040 { 2 } else { 0 };
        }
        self.votes = next;
        Ok(())
    }
    /// Set the PowerHAL request, or withdraw it with -1.
    pub fn request(&mut self, opp: i32) -> HwResult {
        let hal = match opp {
            -1 => None,
            0..=7 => Some(opp as u8),
            _ => return Err(HwError::Invalid),
        };
        self.update(Votes { hal, ..self.votes })
    }
    /// Use committed rates only, so a failed PLL transition cannot strand a vote.
    pub fn cpu(&mut self, registered: bool, [little, big, prime]: [u32; 3]) -> HwResult {
        let busy = registered && (little >= 1_250_000 || big >= 1_335_000 || prime >= 1_482_000);
        self.update(Votes { busy, ..self.votes })
    }
    /// Mask both votes during system sleep, retaining their latest values for resume.
    pub fn set_suspended(&mut self, suspended: bool) -> HwResult {
        self.update(Votes {
            suspended,
            ..self.votes
        })
    }
    /// True until a newly raised peak floor has been checked, or withdrawn.
    pub fn pending(&self) -> bool {
        self.checks != 0
    }

    /// Verify stable OPP0 without spinning under a CPUFreq policy lock.
    /// The sampler runs this at most twice per rising edge.
    pub fn check_peak(&mut self) -> HwResult {
        if !self.pending() {
            return Ok(());
        }
        self.checks = self.checks.saturating_sub(1);
        if self.io.read32(0xd48)? == 0 && achieved_mt_s(self.io.read32(CURRENT)?) == Some(DDR[0]) {
            self.checks = 0;
        } else if !self.pending() {
            return Err(HwError::Timeout);
        }
        Ok(())
    }

    /// Read the raw HAL vote and achieved combined level separately.
    pub fn status(&mut self) -> HwResult<(i32, u32)> {
        Ok((
            self.votes.hal.map_or(-1, i32::from),
            self.io.read32(CURRENT)?,
        ))
    }
    /// Drop all AP floors on driver removal.
    pub fn release(&mut self) -> HwResult {
        self.update(Votes {
            suspended: true,
            ..Votes::default()
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{Access, MockMmio, MockSmc};
    fn boot(running: bool) -> Dvfsrc<MockMmio> {
        let mut io = MockMmio::default();
        io.regs.insert(0x610, u32::from(running) << 28);
        io.regs.insert(SW_REQ3, u32::MAX);
        let mut fw = MockSmc::default();
        fw.replies.extend([Ok([0; 4]); 5]);
        fw.replies.push_back(Ok([u64::from(running), 0, 0, 0]));
        if !running {
            fw.replies.extend([Ok([0; 4]); 2]);
        }
        let d = Dvfsrc::start(io, &mut fw).unwrap();
        assert_eq!(fw.log.len(), if running { 6 } else { 8 });
        for (i, val) in [56, 52, 40, 32, 28].into_iter().enumerate() {
            assert_eq!(fw.log[i], (VCOREFS, [3, 16 + i as u64, val, 0, 0, 0, 0]));
        }
        assert_eq!(fw.log[5], (VCOREFS, [5, 0, 0, 0, 0, 0, 0]));
        if !running {
            assert_eq!(fw.log[6], (VCOREFS, [0; 7]));
            assert_eq!(fw.log[7], (VCOREFS, [1, 1024, 0, 0, 0, 0, 0]));
        }
        assert_eq!(
            d.io.log[1],
            Access::Write(0x310, if running { 14 } else { 6 })
        );
        for (i, (reg, val)) in INIT.into_iter().enumerate() {
            assert_eq!(d.io.log[2 + i], Access::Write(reg, val));
        }
        assert_eq!(d.io.regs[&SW_REQ3], !MASK | 0x6030);
        d
    }
    #[test]
    fn handoff_and_all_powerhal_floors() {
        let mut d = boot(false);
        d.cpu(true, [0; 3]).unwrap();
        for i in 0..=7 {
            d.request(i).unwrap();
            let bits = if i == 0 { 0x7040 } else { 0x6030 };
            assert_eq!(d.io.regs[&SW_REQ3], !MASK | bits);
            assert_eq!(d.status(), Ok((i, 0)));
        }
        for invalid in [-2, 8, i32::MAX] {
            assert_eq!(d.request(invalid), Err(HwError::Invalid));
        }
        assert_eq!(d.status(), Ok((7, 0)));
        d.release().unwrap();
        assert_eq!(d.io.regs[&SW_REQ3], !MASK);
    }
    #[test]
    fn cpu_floor_release_and_failure_do_not_lose_other_votes() {
        let mut d = boot(true);
        d.cpu(true, [1_249_999, 1_334_999, 1_481_999]).unwrap();
        assert_eq!(d.io.regs[&SW_REQ3], !MASK | 0x6030);
        for rates in [[1_250_000, 0, 0], [0, 1_335_000, 0], [0, 0, 1_482_000]] {
            d.cpu(false, rates).unwrap();
            assert_eq!(d.io.regs[&SW_REQ3], !MASK | 0x6030);
            d.cpu(true, rates).unwrap();
            d.request(3).unwrap();
            assert_eq!(d.io.regs[&SW_REQ3], !MASK | 0x7040);
            d.cpu(true, [500000, 437000, 659000]).unwrap();
            assert_eq!(d.io.regs[&SW_REQ3], !MASK | 0x6030);
            d.request(-1).unwrap();
            assert_eq!(d.io.regs[&SW_REQ3], !MASK | 0x6030);
        }
        d.io.script(SW_REQ3, [Err(HwError::Io)]);
        assert_eq!(d.request(0), Err(HwError::Io));
        assert_eq!(d.status(), Ok((-1, 0)));
        let mut fw = MockSmc::default();
        fw.replies.push_back(Ok([u64::MAX; 4]));
        assert!(matches!(
            Dvfsrc::start(MockMmio::default(), &mut fw),
            Err(HwError::Io)
        ));
    }
    #[test]
    fn suspend_masks_and_resume_restores_latest_votes() {
        let mut d = boot(true);
        for (hal, prime, bits) in [
            (-1, 659_000, 0x6030),
            (0, 659_000, 0x7040),
            (7, 2_600_000, 0x7040),
        ] {
            d.request(hal).unwrap();
            d.cpu(true, [0, 0, prime]).unwrap();
            d.set_suspended(true).unwrap();
            assert_eq!(d.io.regs[&SW_REQ3], !MASK);
            assert!(!d.pending());
            assert_eq!(d.status(), Ok((hal, 0)));
            d.set_suspended(false).unwrap();
            assert_eq!(d.io.regs[&SW_REQ3], !MASK | bits);
            assert_eq!(d.pending(), bits == 0x7040);
        }
        d.set_suspended(true).unwrap();
        d.request(0).unwrap();
        d.cpu(true, [0; 3]).unwrap();
        assert_eq!(d.io.regs[&SW_REQ3], !MASK);
        assert!(!d.pending());
        d.request(-1).unwrap();
        d.set_suspended(false).unwrap();
        assert_eq!(d.io.regs[&SW_REQ3], !MASK | 0x6030);
        assert!(!d.pending());
    }

    #[test]
    fn peak_requires_target_idle_and_actual_opp_zero() {
        let mut d = boot(true);
        d.request(0).unwrap();
        d.io.script(0xd48, [Ok(1), Ok(0)]);
        d.io.regs.insert(CURRENT, 1);
        d.check_peak().unwrap();
        assert!(d.pending());
        d.check_peak().unwrap();
        assert!(!d.pending());
        d.request(-1).unwrap();
        d.cpu(true, [0, 2_600_000, 0]).unwrap();
        d.io.regs.insert(CURRENT, 1 << 1);
        d.check_peak().unwrap();
        assert_eq!(d.check_peak(), Err(HwError::Timeout));
        assert!(!d.pending());
        d.cpu(true, [0; 3]).unwrap();
        d.request(0).unwrap();
        d.request(-1).unwrap();
        assert!(!d.pending());
    }

    #[test]
    fn decode_all_combined_levels() {
        for (i, first) in [0, 1, 3, 5, 8, 12, 16, 20].into_iter().enumerate() {
            assert_eq!(achieved_mt_s(1 << first), Some(DDR[i]));
        }
        for i in 0..24 {
            assert!(achieved_mt_s(1 << i).is_some());
        }
        for invalid in [0, 3, 1 << 24] {
            assert_eq!(achieved_mt_s(invalid), None);
        }
    }
}
