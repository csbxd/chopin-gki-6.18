// SPDX-License-Identifier: GPL-2.0-only
//! MediaTek PMIC keys. Both interrupt edges sample the live active-low status.
#![forbid(unsafe_code)]

/// In OF match order. An OF entry points to its immutable variant index.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u8)]
pub enum PmicVariant {
    /// MT6397 PMIC.
    Mt6397,
    /// MT6323 PMIC.
    Mt6323,
    /// MT6331 PMIC.
    Mt6331,
    /// MT6357 PMIC.
    Mt6357,
    /// MT6358 PMIC.
    Mt6358,
    /// MT6359 PMIC.
    Mt6359,
}

/// Physical key slot controlled by the PMIC.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum KeySlot {
    /// Power key input.
    Power,
    /// Home key input.
    Home,
}

/// Per-key debounce, interrupt-select, and long-press reset masks.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct KeyRegs {
    /// Debounce status register address.
    pub deb_reg: u32,
    /// Active-low debounce status bitmask.
    pub deb_mask: u32,
    /// Interrupt edge/enable control register address.
    pub intsel_reg: u32,
    /// Interrupt enable bitmask.
    pub intsel_mask: u32,
    /// Long-press reset enable bitmask in `pmic_rst_reg`.
    pub rst_en_mask: u32,
}

const fn key(
    deb_reg: u32,
    deb_mask: u32,
    intsel_reg: u32,
    intsel_mask: u32,
    rst_en_mask: u32,
) -> KeyRegs {
    KeyRegs {
        deb_reg,
        deb_mask,
        intsel_reg,
        intsel_mask,
        rst_en_mask,
    }
}

/// Variant register map for both key slots and long-press reset.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Registers {
    power: KeyRegs,
    home: KeyRegs,
    /// Long-press reset control register address.
    pub pmic_rst_reg: u32,
    /// Long-press duration field bitmask.
    pub rst_lprst_mask: u32,
    /// True when the PMIC provides dedicated release IRQ lines.
    pub key_release_irq: bool,
}

impl Registers {
    /// Returns the register block for `slot`.
    pub const fn key(self, slot: KeySlot) -> KeyRegs {
        match slot {
            KeySlot::Power => self.power,
            KeySlot::Home => self.home,
        }
    }
}

impl PmicVariant {
    /// Addresses from Linux include/linux/mfd/mt*/registers.h. Keep the
    /// vendor driver's masks even where the MFD exposes additional IRQs.
    pub const fn regs(self) -> Registers {
        match self {
            Self::Mt6397 => Registers {
                power: key(0x144, 0x08, 0x138, 0x10, 0x40),
                home: key(0x14a, 0x10, 0x138, 0x08, 0x20),
                pmic_rst_reg: 0x126,
                rst_lprst_mask: 0x300,
                key_release_irq: false,
            },
            Self::Mt6323 => Registers {
                power: key(0x142, 0x02, 0x16c, 0x10, 0x40),
                home: key(0x142, 0x04, 0x16c, 0x08, 0x20),
                pmic_rst_reg: 0x11a,
                rst_lprst_mask: 0x300,
                key_release_irq: false,
            },
            Self::Mt6331 => Registers {
                power: key(0x11e, 0x02, 0x178, 0x04, 0x200),
                home: key(0x11e, 0x04, 0x178, 0x02, 0x100),
                pmic_rst_reg: 0x166,
                rst_lprst_mask: 0x3000,
                key_release_irq: false,
            },
            Self::Mt6357 => Registers {
                power: key(0x024, 0x02, 0x90e, 0x05, 0x40),
                // C uses MTK_PMIC_HOMEKEY_INDEX (1), not BIT(5).
                home: key(0x024, 0x08, 0x90e, 0x0a, 1),
                pmic_rst_reg: 0x14c,
                rst_lprst_mask: 0x300,
                key_release_irq: false,
            },
            Self::Mt6358 => Registers {
                power: key(0x028, 0x02, 0x910, 0x05, 0x40),
                home: key(0x028, 0x08, 0x910, 0x0a, 0x20),
                pmic_rst_reg: 0x14c,
                rst_lprst_mask: 0x300,
                key_release_irq: true,
            },
            Self::Mt6359 => Registers {
                power: key(0x02a, 0x02, 0x910, 0x05, 0x40),
                home: key(0x02a, 0x08, 0x910, 0x0a, 0x20),
                pmic_rst_reg: 0x14c,
                rst_lprst_mask: 0x300,
                key_release_irq: true,
            },
        }
    }

    /// The release line is another sampling trigger. Press-only wakeup
    /// never suppresses input events, including releases on the main IRQ.
    pub fn on_key_irq(self, slot: KeySlot, reg_val: u32, is_release_irq: bool) -> Option<KeyEvent> {
        let regs = self.regs();
        if is_release_irq && !regs.key_release_irq {
            return None;
        }
        Some(KeyEvent {
            slot,
            pressed: reg_val & regs.key(slot).deb_mask == 0,
        })
    }
}

/// Decoded key press or release event.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct KeyEvent {
    /// Key slot that generated the event.
    pub slot: KeySlot,
    /// True when the key is currently pressed (active-low cleared).
    pub pressed: bool,
}

/// Hardware long-press reset mode from device tree.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum LongPressResetMode {
    /// Disable hardware long-press reset for both keys.
    #[default]
    Disabled,
    /// Enable long-press reset for power key only.
    PowerOnly,
    /// Enable long-press reset for both power and home keys.
    PowerAndHome,
    /// Unknown DT values update the duration but leave both enables alone.
    PreserveEnables,
}

impl From<u32> for LongPressResetMode {
    fn from(mode: u32) -> Self {
        match mode {
            0 => Self::Disabled,
            1 => Self::PowerOnly,
            2 => Self::PowerAndHome,
            _ => Self::PreserveEnables,
        }
    }
}

/// Board and device-tree key policy flags.
#[derive(Clone, Copy, Default)]
pub struct KeyPolicy {
    /// Preserve bootloader/firmware long-press reset configuration.
    pub keep_long_press_reset: bool,
    /// Arm only press IRQs as system wakeup sources.
    pub press_only_wakeup: bool,
    /// Selected long-press reset mode when firmware does not own reset.
    pub long_press_mode: LongPressResetMode,
    /// Raw power-off-time-sec field, shifted as in the C driver.
    pub power_off_time_sec: u32,
}

/// Masked register update operation.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Update {
    /// Register address.
    pub reg: u32,
    /// Bitmask of bits to modify.
    pub mask: u32,
    /// Replacement bit values within `mask`.
    pub value: u32,
}

impl KeyRegs {
    /// Returns the masked write that enables this key's PMIC interrupt.
    pub fn interrupt_enable(self) -> Update {
        Update {
            reg: self.intsel_reg,
            mask: self.intsel_mask,
            value: self.intsel_mask,
        }
    }
}

/// Exactly one masked update, or no access when firmware owns reset.
pub fn long_press_reset_writes(variant: PmicVariant, policy: KeyPolicy) -> Option<Update> {
    if policy.keep_long_press_reset {
        return None;
    }
    let regs = variant.regs();
    let power = regs.power.rst_en_mask;
    let both = power | regs.home.rst_en_mask;
    let (enable_mask, enables) = match policy.long_press_mode {
        LongPressResetMode::Disabled => (both, 0),
        LongPressResetMode::PowerOnly => (both, power),
        LongPressResetMode::PowerAndHome => (both, both),
        LongPressResetMode::PreserveEnables => (0, 0),
    };
    Some(Update {
        reg: regs.pmic_rst_reg,
        mask: regs.rst_lprst_mask | enable_mask,
        value: policy
            .power_off_time_sec
            .wrapping_shl(regs.rst_lprst_mask.trailing_zeros())
            | enables,
    })
}

/// Only keys with wakeup-source contribute lines to the wake controller.
#[derive(Clone, Copy)]
pub struct KeyIrqs {
    /// Primary press (or combined edge) IRQ number.
    pub press: u32,
    /// Optional dedicated release IRQ number.
    pub release: Option<u32>,
}

enum WakeLine {
    Unused,
    Ready(u32),
    Armed(u32),
}

impl WakeLine {
    fn pair(key: Option<KeyIrqs>, policy: KeyPolicy) -> [Self; 2] {
        let Some(key) = key else {
            return [Self::Unused, Self::Unused];
        };
        let release = match key.release {
            Some(irq) if irq > 0 && !policy.press_only_wakeup => Self::Ready(irq),
            _ => Self::Unused,
        };
        [Self::Ready(key.press), release]
    }
}

/// One non-cloneable owner per device. Only successful wake calls change
/// the line state, so retries cannot accumulate or underflow wake depth.
pub struct WakeState {
    lines: [WakeLine; 4],
}

impl WakeState {
    /// Constructs a wake-line tracker for configured wakeup-capable keys.
    pub fn new(policy: KeyPolicy, power: Option<KeyIrqs>, home: Option<KeyIrqs>) -> Self {
        let [p, pr] = WakeLine::pair(power, policy);
        let [h, hr] = WakeLine::pair(home, policy);
        Self {
            lines: [p, pr, h, hr],
        }
    }

    /// Arm in DT order. If any enable fails, roll back every armed line.
    pub fn plan_suspend(&mut self, mut set_wake: impl FnMut(u32, bool) -> i32) -> i32 {
        for line in &mut self.lines {
            if let WakeLine::Ready(irq) = *line {
                let rc = set_wake(irq, true);
                if rc != 0 {
                    self.plan_resume(set_wake);
                    return rc;
                }
                *line = WakeLine::Armed(irq);
            }
        }
        0
    }

    /// Continue after failures. Failed disables remain armed for a retry.
    pub fn plan_resume(&mut self, mut set_wake: impl FnMut(u32, bool) -> i32) -> i32 {
        let mut first_error = 0;
        for line in &mut self.lines {
            if let WakeLine::Armed(irq) = *line {
                let rc = set_wake(irq, false);
                if rc == 0 {
                    *line = WakeLine::Ready(irq);
                } else if first_error == 0 {
                    first_error = rc;
                }
            }
        }
        first_error
    }
}

#[cfg(test)]
mod tests {
    use super::PmicVariant::*;
    use super::*;
    use std::vec::Vec;

    // Independent golden values from the six mtk_pmic_regs initializers.
    // Each tuple is (status, active-low bit, interrupt register, bits, reset).
    type Row = (u32, u32, u32, u32, u32);
    #[rustfmt::skip]
    const TABLE: [(PmicVariant, Row, Row, u32, u32, bool); 6] = [
        (Mt6397, (0x144, 8, 0x138, 16, 64), (0x14a, 16, 0x138, 8, 32), 0x126, 8, false),
        (Mt6323, (0x142, 2, 0x16c, 16, 64), (0x142, 4, 0x16c, 8, 32), 0x11a, 8, false),
        (Mt6331, (0x11e, 2, 0x178, 4, 512), (0x11e, 4, 0x178, 2, 256), 0x166, 12, false),
        (Mt6357, (0x024, 2, 0x90e, 5, 64), (0x024, 8, 0x90e, 10, 1), 0x14c, 8, false),
        (Mt6358, (0x028, 2, 0x910, 5, 64), (0x028, 8, 0x910, 10, 32), 0x14c, 8, true),
        (Mt6359, (0x02a, 2, 0x910, 5, 64), (0x02a, 8, 0x910, 10, 32), 0x14c, 8, true),
    ];

    #[test]
    fn all_registers_and_interrupt_updates() {
        for (v, power, home, reset, shift, separate) in TABLE {
            let regs = v.regs();
            assert_eq!(regs.pmic_rst_reg, reset);
            assert_eq!(regs.rst_lprst_mask, 3 << shift);
            assert_eq!(regs.key_release_irq, separate);
            for (slot, row) in [(KeySlot::Power, power), (KeySlot::Home, home)] {
                let r = regs.key(slot);
                assert_eq!(
                    (
                        r.deb_reg,
                        r.deb_mask,
                        r.intsel_reg,
                        r.intsel_mask,
                        r.rst_en_mask
                    ),
                    row
                );
                assert_eq!(
                    r.interrupt_enable(),
                    Update {
                        reg: row.2,
                        mask: row.3,
                        value: row.3
                    }
                );
            }
        }
    }

    #[test]
    fn every_status_and_irq_source_samples_the_level() {
        for (v, power, home, _, _, separate) in TABLE {
            for (slot, mask) in [(KeySlot::Power, power.1), (KeySlot::Home, home.1)] {
                for word in 0..=u32::from(u16::MAX) {
                    let event = KeyEvent {
                        slot,
                        pressed: word & mask == 0,
                    };
                    assert_eq!(v.on_key_irq(slot, word, false), Some(event));
                    assert_eq!(v.on_key_irq(slot, word, true), separate.then_some(event));
                }
            }
        }
    }

    #[test]
    fn all_modes_timeouts_and_firmware_overrides() {
        for (v, p, h, reg, shift, _) in TABLE {
            for mode in [0, 1, 2, 3, u32::MAX] {
                for sec in [0, 1, 2, 3, 4, u32::MAX] {
                    let policy = KeyPolicy {
                        long_press_mode: mode.into(),
                        power_off_time_sec: sec,
                        ..KeyPolicy::default()
                    };
                    let mask = (3 << shift) | if mode <= 2 { p.4 | h.4 } else { 0 };
                    let mut value = sec << shift;
                    if mode == 2 {
                        value |= h.4;
                    }
                    if mode == 1 || mode == 2 {
                        value |= p.4;
                    }
                    assert_eq!(
                        long_press_reset_writes(v, policy),
                        Some(Update { reg, mask, value })
                    );
                    assert_eq!(
                        long_press_reset_writes(
                            v,
                            KeyPolicy {
                                keep_long_press_reset: true,
                                ..policy
                            }
                        ),
                        None
                    );
                }
            }
        }
    }

    #[test]
    fn missing_properties_disable_reset_and_clear_time() {
        assert_eq!(
            long_press_reset_writes(Mt6359, KeyPolicy::default()),
            Some(Update {
                reg: 0x14c,
                mask: 0x360,
                value: 0
            })
        );
    }

    const POWER: KeyIrqs = KeyIrqs {
        press: 10,
        release: Some(11),
    };
    const HOME: KeyIrqs = KeyIrqs {
        press: 12,
        release: Some(13),
    };

    #[test]
    fn chopin_mt6359_preserves_reset_and_reports_both_edges() {
        let policy = KeyPolicy {
            keep_long_press_reset: true,
            press_only_wakeup: true,
            ..KeyPolicy::default()
        };
        assert_eq!(long_press_reset_writes(Mt6359, policy), None);
        let mut wake = WakeState::new(policy, Some(POWER), None);
        let mut calls = Vec::new();
        let mut set = |irq, on| {
            calls.push((irq, on));
            0
        };
        assert_eq!(wake.plan_suspend(&mut set), 0);
        assert_eq!(wake.plan_resume(&mut set), 0);
        assert_eq!(calls, [(10, true), (10, false)]);
        for (status, release) in [(8, false), (10, true)] {
            assert_eq!(
                Mt6359
                    .on_key_irq(KeySlot::Power, status, release)
                    .map(|e| e.pressed),
                Some(!release)
            );
        }
    }

    #[test]
    fn wake_sources_release_policy_and_repeated_transitions() {
        for power in [
            None,
            Some(POWER),
            Some(KeyIrqs {
                release: None,
                ..POWER
            }),
        ] {
            for home in [
                None,
                Some(HOME),
                Some(KeyIrqs {
                    release: Some(0),
                    ..HOME
                }),
            ] {
                for press_only_wakeup in [false, true] {
                    let mut wake = WakeState::new(
                        KeyPolicy {
                            press_only_wakeup,
                            ..KeyPolicy::default()
                        },
                        power,
                        home,
                    );
                    let mut expected = Vec::new();
                    for on in [true, false] {
                        for k in [power, home].into_iter().flatten() {
                            expected.push((k.press, on));
                            if let Some(r) = k.release.filter(|r| *r > 0 && !press_only_wakeup) {
                                expected.push((r, on));
                            }
                        }
                    }
                    for _ in 0..2 {
                        let mut calls = Vec::new();
                        let mut set = |irq, on| {
                            calls.push((irq, on));
                            0
                        };
                        assert_eq!(wake.plan_resume(&mut set), 0);
                        assert_eq!(wake.plan_suspend(&mut set), 0);
                        assert_eq!(wake.plan_suspend(&mut set), 0);
                        assert_eq!(wake.plan_resume(&mut set), 0);
                        assert_eq!(wake.plan_resume(&mut set), 0);
                        assert_eq!(calls, expected);
                    }
                }
            }
        }
    }

    #[test]
    fn failure_at_each_enable_rolls_back_only_successful_lines() {
        for failed in 10..=13 {
            let mut wake = WakeState::new(KeyPolicy::default(), Some(POWER), Some(HOME));
            let mut calls = Vec::new();
            let mut set = |irq, on| {
                calls.push((irq, on));
                if irq == failed && on {
                    -5
                } else {
                    0
                }
            };
            assert_eq!(wake.plan_suspend(&mut set), -5);
            assert_eq!(wake.plan_resume(&mut set), 0);
            let expected: Vec<_> = (10..=failed)
                .map(|i| (i, true))
                .chain((10..failed).map(|i| (i, false)))
                .collect();
            assert_eq!(calls, expected);
        }
    }

    #[test]
    fn failed_rollback_is_retried_without_double_enable() {
        let mut wake = WakeState::new(KeyPolicy::default(), Some(POWER), Some(HOME));
        assert_eq!(
            wake.plan_suspend(|irq, on| match (irq, on) {
                (13, true) => -5,
                (11, false) => -6,
                _ => 0,
            }),
            -5
        );
        let mut calls = Vec::new();
        assert_eq!(
            wake.plan_suspend(|irq, on| {
                calls.push((irq, on));
                0
            }),
            0
        );
        assert_eq!(calls, [(10, true), (12, true), (13, true)]);
        assert_eq!(
            wake.plan_resume(|irq, _| match irq {
                10 => -7,
                12 => -8,
                _ => 0,
            }),
            -7
        );
        calls.clear();
        assert_eq!(
            wake.plan_resume(|irq, on| {
                calls.push((irq, on));
                0
            }),
            0
        );
        assert_eq!(calls, [(10, false), (12, false)]);
    }
}
