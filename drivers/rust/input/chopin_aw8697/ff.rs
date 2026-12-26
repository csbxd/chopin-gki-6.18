// SPDX-License-Identifier: GPL-2.0-only
//! AW8697 input identity and supported force-feedback effects.
pub(super) use super::kmi::input_ff::{
    ff_effect, input_ff_create, EV_FF, FF_CONSTANT, FF_CUSTOM, FF_GAIN, FF_PERIODIC,
};
pub(super) const BUS_I2C: u16 = 0x18;
