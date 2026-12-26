// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 audio clock cells. All three banks use active-low, in-place gates.
#![forbid(unsafe_code)]

use core::ffi::CStr;

/// Number of onecell slots in mediatek,mt6893-clk.h.
pub const CLK_AUD_NR_CLK: usize = 32;
/// Added by mtk_clk_register_gate even for plain GATE_MTK entries.
pub const CLK_SET_RATE_PARENT: u32 = 1 << 2;

/// Immutable registration and register data for one CCF clock.
pub struct GateSpec {
    /// Device-tree clock specifier.
    pub id: u32,
    /// CCF clock name.
    pub name: &'static CStr,
    /// CCF parent name.
    pub parent: &'static CStr,
    /// Byte offset in the shared audsys regmap.
    pub reg_offset: u32,
    /// Clock-gating bit in this bank.
    pub bit: u8,
    /// Effective CCF flags.
    pub flags: u32,
}

const fn gate(
    id: u32,
    name: &'static CStr,
    parent: &'static CStr,
    reg_offset: u32,
    bit: u8,
) -> GateSpec {
    GateSpec {
        id,
        name,
        parent,
        reg_offset,
        bit,
        flags: CLK_SET_RATE_PARENT,
    }
}

/// clk-mt6893-afe.c aud_clks in DT cell order.
pub static AUD_GATES: [GateSpec; CLK_AUD_NR_CLK] = [
    gate(0, c"aud_afe", c"audio_sel", 0x0000, 2),
    gate(1, c"aud_22m", c"aud_engen1_sel", 0x0000, 8),
    gate(2, c"aud_24m", c"aud_engen2_sel", 0x0000, 9),
    gate(3, c"aud_apll2_tuner", c"aud_engen2_sel", 0x0000, 18),
    gate(4, c"aud_apll_tuner", c"aud_engen1_sel", 0x0000, 19),
    gate(5, c"aud_tdm", c"aud_1_sel", 0x0000, 20),
    gate(6, c"aud_adc", c"audio_sel", 0x0000, 24),
    gate(7, c"aud_dac", c"audio_sel", 0x0000, 25),
    gate(8, c"aud_dac_predis", c"audio_sel", 0x0000, 26),
    gate(9, c"aud_tml", c"audio_sel", 0x0000, 27),
    gate(10, c"aud_nle", c"audio_sel", 0x0000, 28),
    gate(11, c"aud_i2s1_b", c"audio_sel", 0x0004, 4),
    gate(12, c"aud_i2s2_b", c"audio_sel", 0x0004, 5),
    gate(13, c"aud_i2s3_b", c"audio_sel", 0x0004, 6),
    gate(14, c"aud_i2s4_b", c"audio_sel", 0x0004, 7),
    gate(15, c"aud_connsys_i2s_asrc", c"audio_sel", 0x0004, 12),
    gate(16, c"aud_general1_asrc", c"audio_sel", 0x0004, 13),
    gate(17, c"aud_general2_asrc", c"audio_sel", 0x0004, 14),
    gate(18, c"aud_dac_hires", c"audio_h_sel", 0x0004, 15),
    gate(19, c"aud_adc_hires", c"audio_h_sel", 0x0004, 16),
    gate(20, c"aud_adc_hires_tml", c"audio_h_sel", 0x0004, 17),
    gate(21, c"aud_adda6_adc", c"audio_sel", 0x0004, 20),
    gate(22, c"aud_adda6_adc_hires", c"audio_h_sel", 0x0004, 21),
    gate(23, c"aud_3rd_dac", c"audio_sel", 0x0004, 28),
    gate(24, c"aud_3rd_dac_predis", c"audio_sel", 0x0004, 29),
    gate(25, c"aud_3rd_dac_tml", c"audio_sel", 0x0004, 30),
    gate(26, c"aud_3rd_dac_hires", c"audio_h_sel", 0x0004, 31),
    gate(27, c"aud_i2s5_b", c"audio_sel", 0x0008, 0),
    gate(28, c"aud_i2s6_b", c"audio_sel", 0x0008, 1),
    gate(29, c"aud_i2s7_b", c"audio_sel", 0x0008, 2),
    gate(30, c"aud_i2s8_b", c"audio_sel", 0x0008, 3),
    gate(31, c"aud_i2s9_b", c"audio_sel", 0x0008, 4),
];

const fn mask(bit: u8) -> u32 {
    if bit < 32 {
        1u32 << bit
    } else {
        0
    }
}

/// A cleared gate bit enables the clock. Invalid bits are never enabled.
pub const fn is_enabled(reg_val: u32, bit: u8) -> bool {
    bit < 32 && reg_val & mask(bit) == 0
}

/// Mask and value for regmap_update_bits. Invalid bits produce a no-op.
pub const fn enable_update(bit: u8) -> (u32, u32) {
    (mask(bit), 0)
}

/// Mask and value for gating the clock without changing its neighbours.
pub const fn disable_update(bit: u8) -> (u32, u32) {
    (mask(bit), mask(bit))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn binding_order_and_registers() {
        let names = [
            "aud_afe",
            "aud_22m",
            "aud_24m",
            "aud_apll2_tuner",
            "aud_apll_tuner",
            "aud_tdm",
            "aud_adc",
            "aud_dac",
            "aud_dac_predis",
            "aud_tml",
            "aud_nle",
            "aud_i2s1_b",
            "aud_i2s2_b",
            "aud_i2s3_b",
            "aud_i2s4_b",
            "aud_connsys_i2s_asrc",
            "aud_general1_asrc",
            "aud_general2_asrc",
            "aud_dac_hires",
            "aud_adc_hires",
            "aud_adc_hires_tml",
            "aud_adda6_adc",
            "aud_adda6_adc_hires",
            "aud_3rd_dac",
            "aud_3rd_dac_predis",
            "aud_3rd_dac_tml",
            "aud_3rd_dac_hires",
            "aud_i2s5_b",
            "aud_i2s6_b",
            "aud_i2s7_b",
            "aud_i2s8_b",
            "aud_i2s9_b",
        ];
        let bits = [
            2, 8, 9, 18, 19, 20, 24, 25, 26, 27, 28, 4, 5, 6, 7, 12, 13, 14, 15, 16, 17, 20, 21,
            28, 29, 30, 31, 0, 1, 2, 3, 4,
        ];
        assert_eq!(AUD_GATES.len(), 32);
        for (id, g) in AUD_GATES.iter().enumerate() {
            let parent = match id {
                1 | 4 => c"aud_engen1_sel",
                2 | 3 => c"aud_engen2_sel",
                5 => c"aud_1_sel",
                18..=20 | 22 | 26 => c"audio_h_sel",
                _ => c"audio_sel",
            };
            let reg = match id {
                0..=10 => 0,
                11..=26 => 4,
                _ => 8,
            };
            assert_eq!(g.id as usize, id);
            assert_eq!(g.name.to_bytes(), names[id].as_bytes());
            assert_eq!(g.parent, parent);
            assert_eq!((g.reg_offset, g.bit, g.flags), (reg, bits[id], 4));
        }
    }

    #[test]
    fn unique_slots_and_bits() {
        let mut seen = [0u32; 3];
        for g in &AUD_GATES {
            assert!(g.bit < 32);
            let bank = &mut seen[(g.reg_offset / 4) as usize];
            let bit = 1 << g.bit;
            assert_eq!(*bank & bit, 0);
            *bank |= bit;
        }
        assert_eq!(seen.map(u32::count_ones), [11, 16, 5]);
    }

    #[test]
    fn active_low_updates_preserve_other_bits() {
        for bit in 0..32 {
            let flag = 1u32 << bit;
            assert_eq!(enable_update(bit), (flag, 0));
            assert_eq!(disable_update(bit), (flag, flag));
            for initial in [0, u32::MAX, 0xa5a5_5a5a] {
                assert!(is_enabled(initial & !flag, bit));
                assert!(!is_enabled(initial | flag, bit));
            }
        }
        for bit in 32..=u8::MAX {
            assert_eq!(enable_update(bit), (0, 0));
            assert_eq!(disable_update(bit), (0, 0));
            assert!(!is_enabled(0, bit));
        }
    }
}
