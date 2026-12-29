// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 gate banks and wrapper clock source.
#![forbid(unsafe_code)]

use core::ffi::CStr;

/// Require an active parent before CCF reads gate status.
pub const CLK_OPS_PARENT_ENABLE: usize = 1 << 12;

/// One DT clock cell and its write-only set/clear aliases.
pub struct GateSpec {
    /// Linux clock name.
    pub name: &'static CStr,
    /// Parent clock, if the gate participates in a clock hierarchy.
    pub parent: Option<&'static CStr>,
    /// Common clock framework registration flags.
    pub flags: usize,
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
        flags: 0,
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
// Unclocked wrapper MMIO raises an SError. Check i2c_sel too, since LK
// can leave chopin_i2c0 ungated while its source is off.
const fn guarded(mut spec: GateSpec) -> GateSpec {
    spec.flags |= CLK_OPS_PARENT_ENABLE;
    spec
}
const fn wrap(name: &'static CStr, parent: &'static CStr, bit: u8) -> GateSpec {
    guarded(gate(name, Some(parent), 0xe08, 0xe04, 0xe00, bit))
}

// Keep the MT6885 parent selected by register bank and bit, independent of
// the compact DT index. f26m_sel is the stock 1:1 alias of clk26m. The DMA
// pseudo-gate must sit between the real gate and the AXI mux.
/// Infrastructure gates in device-tree cell order.
pub const INFRA_GATES: [GateSpec; 31] = [
    b2(c"chopin_ufs", Some(c"ufs_sel"), 28),                 // 0
    b2(c"chopin_unipro", Some(c"ufs_sel"), 11),              // 1
    b2(c"chopin_ufs_mp", Some(c"clk26m"), 13),               // 2
    b2(c"chopin_ssusb", Some(c"axi_sel"), 1),                // 3
    b2(c"chopin_ssusb_xhci", Some(c"ssusb_xhci_sel"), 31),   // 4
    b0(c"chopin_therm", Some(c"axi_sel"), 10),               // 5
    guarded(b0(c"chopin_i2c0", Some(c"i2c_sel"), 11)),       // 6
    b1(c"chopin_spi0", Some(c"spi_sel"), 1),                 // 7
    b0(c"chopin_btif", Some(c"axi_sel"), 31),                // 8
    b1(c"chopin_apdma_ps", Some(c"axi_sel"), 18),            // 9
    apdma(c"chopin_apdma", Some(c"chopin_apdma_ps"), 31),    // 10
    b1(c"infra_ao_audio", Some(c"axi_sel"), 25),             // 11
    b2(c"infra_ao_audio26m", Some(c"clk26m"), 4),            // 12
    b2(c"chopin_spi1", Some(c"spi_sel"), 6),                 // 13
    b0(c"chopin_pwm_hclk", Some(c"axi_sel"), 15),            // 14
    b0(c"chopin_pwm1", Some(c"pwm_sel"), 16),                // 15
    b0(c"chopin_pwm", Some(c"pwm_sel"), 21),                 // 16
    b2(c"chopin_spi5", Some(c"spi_sel"), 26),                // 17
    b3(c"chopin_dpmaif_main", Some(c"dpmaif_main_sel"), 26), // 18
    b2(c"chopin_dpmaif_blk", Some(c"axi_sel"), 3),           // 19
    b1(c"chopin_ccif_ap", Some(c"axi_sel"), 23),             // 20
    b1(c"chopin_ccif_md", Some(c"axi_sel"), 26),             // 21
    b1(c"chopin_ccif1_ap", Some(c"axi_sel"), 12),            // 22
    b1(c"chopin_ccif1_md", Some(c"axi_sel"), 13),            // 23
    b3(c"chopin_ccif2_ap", Some(c"axi_sel"), 16),            // 24
    b3(c"chopin_ccif2_md", Some(c"axi_sel"), 17),            // 25
    b3(c"chopin_ccif4_md", Some(c"axi_sel"), 29),            // 26
    b3(c"chopin_ccif5_md", Some(c"axi_sel"), 10),            // 27
    b0(c"chopin_gce", Some(c"axi_sel"), 8),                  // 28
    b0(c"chopin_gce_26m", Some(c"axi_sel"), 27),             // 29
    b0(c"chopin_gce2", Some(c"axi_sel"), 9),                 // 30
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
    fn i2c_parent_enable_flags() {
        assert_eq!(CLK_OPS_PARENT_ENABLE, 1 << 12);
        for gate in WRAP_C_GATES
            .iter()
            .chain(&WRAP_N_GATES)
            .chain(&WRAP_S_GATES)
            .chain(&WRAP_E_GATES)
        {
            assert_eq!(gate.flags, CLK_OPS_PARENT_ENABLE, "{:?}", gate.name);
        }
        assert_eq!(INFRA_GATES[6].name, c"chopin_i2c0");
        for (index, gate) in INFRA_GATES.iter().enumerate() {
            let expected = if index == 6 { CLK_OPS_PARENT_ENABLE } else { 0 };
            assert_eq!(gate.flags, expected, "{:?}", gate.name);
        }
    }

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
            assert_eq!(INFRA_GATES[i].parent, Some(c"spi_sel"));
        }
    }
    #[test]
    fn stock_parent_votes() {
        for (gate, parent) in INFRA_GATES.iter().zip([
            c"ufs_sel",
            c"ufs_sel",
            c"clk26m",
            c"axi_sel",
            c"ssusb_xhci_sel",
            c"axi_sel",
            c"i2c_sel",
            c"spi_sel",
            c"axi_sel",
            c"axi_sel",
            c"chopin_apdma_ps",
            c"axi_sel",
            c"clk26m",
            c"spi_sel",
            c"axi_sel",
            c"pwm_sel",
            c"pwm_sel",
            c"spi_sel",
            c"dpmaif_main_sel",
            c"axi_sel",
            c"axi_sel",
            c"axi_sel",
            c"axi_sel",
            c"axi_sel",
            c"axi_sel",
            c"axi_sel",
            c"axi_sel",
            c"axi_sel",
            c"axi_sel",
            c"axi_sel",
            c"axi_sel",
        ]) {
            assert_eq!(gate.parent, Some(parent), "{:?}", gate.name);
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
