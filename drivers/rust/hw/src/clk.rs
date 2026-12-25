// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 gate banks and wrapper clock source.
#![forbid(unsafe_code)]

use core::ffi::CStr;

/// One DT clock cell and its write-only set/clear aliases.
pub struct GateSpec {
    /// Linux clock name.
    pub name: &'static CStr,
    /// Parent clock, if the gate participates in a clock hierarchy.
    pub parent: Option<&'static CStr>,
    set_ofs: u32,
    clr_ofs: u32,
    sta_ofs: u32,
    mask: u32,
}

const fn gate(
    name: &'static CStr,
    parent: Option<&'static CStr>,
    set_ofs: u32,
    clr_ofs: u32,
    sta_ofs: u32,
    bit: u8,
) -> GateSpec {
    GateSpec {
        name,
        parent,
        set_ofs,
        clr_ofs,
        sta_ofs,
        mask: 1u32 << bit,
    }
}

// MT6893 infracfg_ao gate banks (verified against stock 4.14 clk-mt6885.c & chopin/clk-chopin.c).
const fn b0(name: &'static CStr, parent: Option<&'static CStr>, bit: u8) -> GateSpec {
    gate(name, parent, 0x80, 0x84, 0x90, bit)
}
const fn b1(name: &'static CStr, parent: Option<&'static CStr>, bit: u8) -> GateSpec {
    gate(name, parent, 0x88, 0x8c, 0x94, bit)
}
const fn b2(name: &'static CStr, parent: Option<&'static CStr>, bit: u8) -> GateSpec {
    gate(name, parent, 0xa4, 0xa8, 0xac, bit)
}
const fn b3(name: &'static CStr, parent: Option<&'static CStr>, bit: u8) -> GateSpec {
    gate(name, parent, 0xc0, 0xc4, 0xc8, bit)
}
const fn apdma(name: &'static CStr, parent: Option<&'static CStr>, bit: u8) -> GateSpec {
    gate(name, parent, 0xd0, 0xd4, 0xd8, bit)
}
const fn wrap(name: &'static CStr, parent: &'static CStr, bit: u8) -> GateSpec {
    gate(name, Some(parent), 0xe08, 0xe04, 0xe00, bit)
}

// Index equals DT clock specifier cell (0..=30).
/// Infrastructure gates in device-tree cell order.
pub const INFRA_GATES: [GateSpec; 31] = [
    b2(c"chopin_ufs", None, 28),                          // 0
    b2(c"chopin_unipro", None, 11),                       // 1
    b2(c"chopin_ufs_mp", None, 13),                       // 2
    b2(c"chopin_ssusb", None, 1),                         // 3
    b2(c"chopin_ssusb_xhci", None, 31),                   // 4
    b0(c"chopin_therm", None, 10),                        // 5
    b0(c"chopin_i2c0", None, 11),                         // 6
    b1(c"chopin_spi0", None, 1),                          // 7
    b0(c"chopin_btif", None, 31),                         // 8
    b1(c"chopin_apdma_ps", None, 18),                     // 9
    apdma(c"chopin_apdma", Some(c"chopin_apdma_ps"), 31), // 10
    b1(c"infra_ao_audio", None, 25),                      // 11
    b2(c"infra_ao_audio26m", Some(c"clk26m"), 4),         // 12
    b2(c"chopin_spi1", None, 6),                          // 13
    b0(c"chopin_pwm_hclk", None, 15),                     // 14
    b0(c"chopin_pwm1", None, 16),                         // 15
    b0(c"chopin_pwm", None, 21),                          // 16
    b2(c"chopin_spi5", None, 26),                         // 17
    b3(c"chopin_dpmaif_main", None, 26),                  // 18
    b2(c"chopin_dpmaif_blk", None, 3),                    // 19
    b1(c"chopin_ccif_ap", None, 23),                      // 20
    b1(c"chopin_ccif_md", None, 26),                      // 21
    b1(c"chopin_ccif1_ap", None, 12),                     // 22
    b1(c"chopin_ccif1_md", None, 13),                     // 23
    b3(c"chopin_ccif2_ap", None, 16),                     // 24
    b3(c"chopin_ccif2_md", None, 17),                     // 25
    b3(c"chopin_ccif4_md", None, 29),                     // 26
    b3(c"chopin_ccif5_md", None, 10),                     // 27
    b0(c"chopin_gce", None, 8),                           // 28
    b0(c"chopin_gce_26m", None, 27),                      // 29
    b0(c"chopin_gce2", None, 9),                          // 30
];

/// Central I²C wrapper.
pub const WRAP_C_GATES: [GateSpec; 1] = [wrap(c"chopin_i2c0_wrap", c"chopin_i2c0", 0)];
/// North I²C wrapper.
pub const WRAP_N_GATES: [GateSpec; 2] = [
    wrap(c"chopin_i2c6_wrap", c"chopin_i2c0", 1),
    wrap(c"chopin_i2c5_wrap", c"chopin_iic_src", 0),
];
/// South I²C wrapper.
pub const WRAP_S_GATES: [GateSpec; 4] = [
    wrap(c"chopin_i2c7_wrap", c"chopin_iic_src", 3),
    wrap(c"chopin_i2c2_wrap", c"chopin_iic_src", 1),
    wrap(c"chopin_i2c4_wrap", c"chopin_iic_src", 2),
    wrap(c"chopin_i2c8_wrap", c"chopin_iic_src", 4),
];
/// East I²C wrapper.
pub const WRAP_E_GATES: [GateSpec; 1] = [wrap(c"chopin_i2c9_wrap", c"chopin_iic_src", 1)];

/// Clock source mux in TOPCKGEN.
pub const IIC_MUX: u32 = 0xb0;
/// Decode the I²C source frequency in Hz; selector 3 is reserved.
pub fn iic_rate(raw: u32) -> Option<usize> {
    [26_000_000, 68_250_000, 124_800_000]
        .get(((raw >> 8) & 3) as usize)
        .copied()
}

impl GateSpec {
    /// Return the write offset and mask. Clearing a gate enables the clock.
    pub fn command(&self, enable: bool) -> (usize, u32) {
        let off = if enable { self.clr_ofs } else { self.set_ofs };
        (off as usize, self.mask)
    }
    /// Offset of the read-only gate status register.
    pub fn status(&self) -> usize {
        self.sta_ofs as usize
    }
    /// Decode active-low gate status.
    pub fn enabled(&self, status: u32) -> bool {
        status & self.mask == 0
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn dt_cells_and_polarity() {
        let banks = [
            (0x80, 0x90),
            (0x88, 0x94),
            (0xa4, 0xac),
            (0xc0, 0xc8),
            (0xd0, 0xd8),
        ];
        let cells = [
            (2, 28),
            (2, 11),
            (2, 13),
            (2, 1),
            (2, 31),
            (0, 10),
            (0, 11),
            (1, 1),
            (0, 31),
            (1, 18),
            (4, 31),
            (1, 25),
            (2, 4),
            (2, 6),
            (0, 15),
            (0, 16),
            (0, 21),
            (2, 26),
            (3, 26),
            (2, 3),
            (1, 23),
            (1, 26),
            (1, 12),
            (1, 13),
            (3, 16),
            (3, 17),
            (3, 29),
            (3, 10),
            (0, 8),
            (0, 27),
            (0, 9),
        ];
        for (g, (bank, bit)) in INFRA_GATES.iter().zip(cells) {
            let (set, status) = banks[bank];
            assert_eq!(g.command(false), (set, 1 << bit));
            assert_eq!(g.command(true), (set + 4, 1 << bit));
            assert_eq!(g.status(), status);
            assert!(!g.enabled(1 << bit));
            assert!(g.enabled(!(1 << bit)));
        }
        for (i, name) in [
            (7, c"chopin_spi0"),
            (13, c"chopin_spi1"),
            (17, c"chopin_spi5"),
        ] {
            assert_eq!(INFRA_GATES[i].name, name);
            assert_eq!(INFRA_GATES[i].parent, None);
        }
    }
    #[test]
    fn wrappers_and_source_mux() {
        let gates = WRAP_C_GATES
            .iter()
            .chain(&WRAP_N_GATES)
            .chain(&WRAP_S_GATES)
            .chain(&WRAP_E_GATES);
        for (i, (g, bit)) in gates.zip([0, 1, 0, 3, 1, 2, 4, 1]).enumerate() {
            assert_eq!(g.command(true), (0xe04, 1 << bit));
            assert_eq!(g.command(false), (0xe08, 1 << bit));
            assert_eq!(g.status(), 0xe00);
            assert_eq!(
                g.parent,
                Some(if i < 2 {
                    c"chopin_i2c0"
                } else {
                    c"chopin_iic_src"
                })
            );
        }
        assert_eq!(
            [0, 1, 2, 3].map(|sel| iic_rate(0xffff_fcff | (sel << 8))),
            [Some(26_000_000), Some(68_250_000), Some(124_800_000), None]
        );
    }
}
