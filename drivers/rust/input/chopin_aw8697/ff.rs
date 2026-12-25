// SPDX-License-Identifier: GPL-2.0-only
//! Force-feedback ABI layouts for the GKI input core.
//! Android 17 6.18.67 arm64 vmlinux BTF. The shared input binding exposes
//! ff_device as opaque. Keep the effect tag for the CFI-checked upload hook.

use super::kmi::input::input_dev;
use core::{ffi::c_void, mem::MaybeUninit};
use kernel::bindings as b;

#[derive(Clone, Copy)]
#[repr(C)]
pub(crate) struct FfTrigger {
    pub(crate) button: u16,
    pub(crate) interval: u16,
}
#[derive(Clone, Copy)]
#[repr(C)]
pub(crate) struct FfReplay {
    pub(crate) length: u16,
    pub(crate) delay: u16,
}
#[derive(Clone, Copy)]
#[repr(C)]
pub(crate) struct FfEnvelope {
    pub(crate) attack_length: u16,
    pub(crate) attack_level: u16,
    pub(crate) fade_length: u16,
    pub(crate) fade_level: u16,
}
#[derive(Clone, Copy)]
#[repr(C)]
pub(crate) struct FfConstant {
    pub(crate) level: i16,
    pub(crate) envelope: FfEnvelope,
}
#[derive(Clone, Copy)]
#[repr(C)]
pub(crate) struct FfPeriodic {
    pub(crate) waveform: u16,
    pub(crate) period: u16,
    pub(crate) magnitude: i16,
    pub(crate) offset: i16,
    pub(crate) phase: u16,
    pub(crate) envelope: FfEnvelope,
    pub(crate) custom_len: u32,
    pub(crate) custom_data: *mut i16,
}
#[repr(C)]
pub(crate) union FfUnion {
    pub(crate) constant: FfConstant,
    pub(crate) periodic: FfPeriodic,
    pub(crate) bytes: [u8; 32],
}
#[repr(C)]
#[allow(non_camel_case_types)]
pub(crate) struct ff_effect {
    pub(crate) type_: u16,
    pub(crate) id: i16,
    pub(crate) direction: u16,
    pub(crate) trigger: FfTrigger,
    pub(crate) replay: FfReplay,
    pub(crate) u: FfUnion,
}

pub(crate) type Upload =
    unsafe extern "C" fn(*mut input_dev, *mut ff_effect, *mut ff_effect) -> i32;
pub(crate) type Playback = unsafe extern "C" fn(*mut input_dev, i32, i32) -> i32;
pub(crate) type SetGain = unsafe extern "C" fn(*mut input_dev, u16);

#[repr(C)]
pub(crate) struct FfDevice {
    pub(crate) upload: Option<Upload>,
    pub(crate) erase: Option<unsafe extern "C" fn(*mut input_dev, i32) -> i32>,
    pub(crate) playback: Option<Playback>,
    pub(crate) set_gain: Option<SetGain>,
    pub(crate) set_autocenter: Option<unsafe extern "C" fn(*mut input_dev, u16)>,
    pub(crate) destroy: Option<unsafe extern "C" fn(*mut FfDevice)>,
    pub(crate) private: *mut c_void,
    pub(crate) ffbit: [usize; 2],
    pub(crate) mutex: b::mutex,
    pub(crate) max_effects: i32,
    pub(crate) effects: *mut ff_effect,
    pub(crate) reserved: u64,
    pub(crate) effect_owners: [*mut b::file; 0],
}

const _: () = assert!(core::mem::size_of::<FfTrigger>() == 4);
const _: () = assert!(core::mem::offset_of!(FfTrigger, button) == 0);
const _: () = assert!(core::mem::offset_of!(FfTrigger, interval) == 2);
const _: () = assert!(core::mem::size_of::<FfReplay>() == 4);
const _: () = assert!(core::mem::offset_of!(FfReplay, length) == 0);
const _: () = assert!(core::mem::offset_of!(FfReplay, delay) == 2);
const _: () = assert!(core::mem::size_of::<FfEnvelope>() == 8);
const _: () = assert!(core::mem::offset_of!(FfEnvelope, attack_length) == 0);
const _: () = assert!(core::mem::offset_of!(FfEnvelope, attack_level) == 2);
const _: () = assert!(core::mem::offset_of!(FfEnvelope, fade_length) == 4);
const _: () = assert!(core::mem::offset_of!(FfEnvelope, fade_level) == 6);
const _: () = assert!(core::mem::size_of::<FfConstant>() == 10);
const _: () = assert!(core::mem::offset_of!(FfConstant, level) == 0);
const _: () = assert!(core::mem::offset_of!(FfConstant, envelope) == 2);
const _: () = assert!(core::mem::size_of::<FfPeriodic>() == 32);
const _: () = assert!(core::mem::offset_of!(FfPeriodic, waveform) == 0);
const _: () = assert!(core::mem::offset_of!(FfPeriodic, period) == 2);
const _: () = assert!(core::mem::offset_of!(FfPeriodic, magnitude) == 4);
const _: () = assert!(core::mem::offset_of!(FfPeriodic, offset) == 6);
const _: () = assert!(core::mem::offset_of!(FfPeriodic, phase) == 8);
const _: () = assert!(core::mem::offset_of!(FfPeriodic, envelope) == 10);
const _: () = assert!(core::mem::offset_of!(FfPeriodic, custom_len) == 20);
const _: () = assert!(core::mem::offset_of!(FfPeriodic, custom_data) == 24);
const _: () = assert!(core::mem::size_of::<FfUnion>() == 32);
const _: () = assert!(core::mem::offset_of!(FfUnion, constant) == 0);
const _: () = assert!(core::mem::offset_of!(FfUnion, periodic) == 0);
const _: () = assert!(core::mem::offset_of!(FfUnion, bytes) == 0);
const _: () = assert!(core::mem::size_of::<ff_effect>() == 48);
const _: () = assert!(core::mem::offset_of!(ff_effect, type_) == 0);
const _: () = assert!(core::mem::offset_of!(ff_effect, id) == 2);
const _: () = assert!(core::mem::offset_of!(ff_effect, direction) == 4);
const _: () = assert!(core::mem::offset_of!(ff_effect, trigger) == 6);
const _: () = assert!(core::mem::offset_of!(ff_effect, replay) == 10);
const _: () = assert!(core::mem::offset_of!(ff_effect, u) == 16);
const _: () = assert!(core::mem::size_of::<FfDevice>() == 136);
const _: () = assert!(core::mem::offset_of!(FfDevice, upload) == 0);
const _: () = assert!(core::mem::offset_of!(FfDevice, erase) == 8);
const _: () = assert!(core::mem::offset_of!(FfDevice, playback) == 16);
const _: () = assert!(core::mem::offset_of!(FfDevice, set_gain) == 24);
const _: () = assert!(core::mem::offset_of!(FfDevice, set_autocenter) == 32);
const _: () = assert!(core::mem::offset_of!(FfDevice, destroy) == 40);
const _: () = assert!(core::mem::offset_of!(FfDevice, private) == 48);
const _: () = assert!(core::mem::offset_of!(FfDevice, ffbit) == 56);
const _: () = assert!(core::mem::offset_of!(FfDevice, mutex) == 72);
const _: () = assert!(core::mem::offset_of!(FfDevice, max_effects) == 112);
const _: () = assert!(core::mem::offset_of!(FfDevice, effects) == 120);
const _: () = assert!(core::mem::offset_of!(FfDevice, reserved) == 128);
const _: () = assert!(core::mem::offset_of!(FfDevice, effect_owners) == 136);
const _: () = assert!(core::mem::offset_of!(input_dev, ff) == 248);
const _: () = assert!(core::mem::size_of::<MaybeUninit<FfDevice>>() == 136);

pub(crate) const FF_CONSTANT: u16 = 0x52;
pub(crate) const FF_PERIODIC: u16 = 0x51;
pub(crate) const FF_CUSTOM: u16 = 0x5d;
pub(crate) const EV_FF: u32 = 0x15;
pub(crate) const FF_GAIN: u32 = 0x60;
pub(crate) const BUS_I2C: u16 = 0x18;

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn input_ff_create(dev: *mut input_dev, max_effects: u32) -> i32;
}
