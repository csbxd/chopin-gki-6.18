// SPDX-License-Identifier: GPL-2.0-only
//! K10A sensor channels, power sequencing and I2C transactions.
#![forbid(unsafe_code)]
use crate::hw_traits::{Delay, HwError as Error, HwResult as Result, I2cBus, Regmap};

/// The only WL outputs wired to the camera. Both indices are one-based.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CameraRail {
    /// Main analog supply.
    MainAnalog,
    /// Main digital supply.
    MainCore,
    /// Front analog supply.
    FrontAnalog,
    /// Front digital supply.
    FrontCore,
    /// Wide digital supply.
    WideCore,
    /// Macro and wide share one analog regulator.
    SharedAnalog,
    /// Main actuator.
    Focus,
}
use CameraRail::*;
impl CameraRail {
    /// Chip, LDO and fixed microvolts.
    pub const fn channel(self) -> (u32, u32, u32) {
        match self {
            MainAnalog => (1, 3, 2_800_000),
            MainCore => (1, 2, 1_104_000),
            FrontAnalog => (1, 4, 2_800_000),
            FrontCore => (1, 1, 1_200_000),
            WideCore => (2, 1, 1_200_000),
            SharedAnalog => (2, 3, 2_800_000),
            Focus => (2, 4, 2_800_000),
        }
    }
    /// Reject the display rail explicitly, even if the lookup grows.
    pub const fn from_indices(chip: u32, ldo: u32) -> Option<Self> {
        match (chip, ldo) {
            (2, 2) => None,
            (1, 3) => Some(MainAnalog),
            (1, 2) => Some(MainCore),
            (1, 4) => Some(FrontAnalog),
            (1, 1) => Some(FrontCore),
            (2, 1) => Some(WideCore),
            (2, 3) => Some(SharedAnalog),
            (2, 4) => Some(Focus),
            _ => None,
        }
    }
}
const _: () = assert!(CameraRail::from_indices(2, 2).is_none());

/// Logical power actions. Reset is active low and PDN drives macro-enable.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Step {
    /// Shared 1.8 V regulator.
    Io,
    /// Voltage-checked external supply.
    Rail(CameraRail),
    /// Macro enable.
    Pdn,
    /// CAMTG mux and pin selection.
    Clock,
    /// Release sensor reset.
    Reset,
}
use Step::*;
/// Fixed wiring, with a private mux descriptor and ordered delay table.
pub struct Channel {
    bus: i32,
    mux: u32,
    shift: u32,
    update: u32,
    bit: u32,
    steps: [(Step, u8); 5],
}
/// Physical slots in the order used by KD_FEATURE.
#[rustfmt::skip]
pub static CHANNELS:[Channel;4]=[
 Channel{bus:2,mux:0x60,shift:16,update:4,bit:22,steps:[(Io,0),(Rail(MainAnalog),0),(Rail(MainCore),2),(Clock,2),(Reset,5)]},
 Channel{bus:4,mux:0x100,shift:8,update:12,bit:0,steps:[(Io,0),(Rail(FrontCore),0),(Rail(FrontAnalog),2),(Clock,2),(Reset,5)]},
 Channel{bus:8,mux:0x70,shift:8,update:4,bit:25,steps:[(Io,1),(Pdn,1),(Rail(SharedAnalog),2),(Clock,1),(Reset,5)]},
 Channel{bus:8,mux:0x70,shift:0,update:4,bit:24,steps:[(Rail(SharedAnalog),0),(Rail(WideCore),0),(Io,2),(Clock,3),(Reset,5)]}
];
impl Channel {
    /// Linux adapter number.
    pub fn bus(&self) -> i32 {
        self.bus
    }
    /// Use the write-one SET/CLR aliases to avoid clobbering adjacent muxes.
    pub fn mclk(&self, top: &mut (impl Regmap + Delay), on: bool) -> Result {
        let set = self.mux.checked_add(4).ok_or(Error::Range)?;
        let clear = self.mux.checked_add(8).ok_or(Error::Range)?;
        let gate = 0x80u32.wrapping_shl(self.shift);
        top.write(set, gate)?;
        if on {
            top.write(clear, 7u32.wrapping_shl(self.shift))?;
            top.write(set, 1u32.wrapping_shl(self.shift))?;
            top.write(clear, gate)?;
        }
        top.write(self.update, 1u32.wrapping_shl(self.bit))?;
        top.delay_us(10);
        let (mask, want) = if on { (0x87, 1) } else { (0x80, 0x80) };
        if (top.read(self.mux)?.wrapping_shr(self.shift)) & mask != want {
            return Err(Error::Io);
        }
        Ok(())
    }
}
/// Power adapter implementations must not acquire a vote on failed enable.
pub trait PowerIo: Delay {
    /// Drive a step in the requested direction.
    fn apply(&mut self, step: Step, on: bool) -> Result;
}
/// A partial release keeps only the votes that need retrying.
#[derive(Default, Debug, PartialEq, Eq)]
pub enum Power {
    /// No references.
    #[default]
    Off,
    /// Active steps in channel order.
    Pending(ActiveSteps),
    /// All steps applied.
    On,
}
/// Private bit representation, constructed only by the sequencer.
#[derive(Debug, PartialEq, Eq)]
pub struct ActiveSteps(u8);
impl Power {
    /// Restore the off state, including partially applied mux writes.
    pub fn down(&mut self, cfg: &Channel, io: &mut impl PowerIo) -> Result {
        let mut bits = match self {
            Self::Off => return Ok(()),
            Self::On => 31,
            Self::Pending(ActiveSteps(v)) => *v,
        };
        let mut first = Ok(());
        for (i, &(step, _)) in cfg.steps.iter().enumerate().rev() {
            if bits & (1u8.wrapping_shl(i as u32)) == 0 {
                continue;
            }
            match io.apply(step, false) {
                Ok(()) => bits &= !(1u8.wrapping_shl(i as u32)),
                Err(e) if first.is_ok() => first = Err(e),
                _ => {}
            }
            io.delay_us(1000);
        }
        *self = if bits == 0 {
            Self::Off
        } else {
            Self::Pending(ActiveSteps(bits))
        };
        first
    }
    /// Acquire each vote once and unwind in reverse on failure.
    pub fn up(&mut self, cfg: &Channel, io: &mut impl PowerIo) -> Result {
        if *self == Self::On {
            return Ok(());
        }
        self.down(cfg, io)?;
        let mut bits = 0;
        for (i, &(step, ms)) in cfg.steps.iter().enumerate() {
            let result = io.apply(step, true);
            if result.is_ok() || step == Clock {
                bits |= 1u8.wrapping_shl(i as u32)
            }
            if let Err(e) = result {
                *self = Self::Pending(ActiveSteps(bits));
                return self.down(cfg, io).and(Err(e));
            }
            io.delay_us(u32::from(ms) * 1000);
        }
        *self = Self::On;
        Ok(())
    }
}

/// Sensor register addressing is tied to the part, not a guessed I2C address.
#[derive(Clone, Copy, Eq, PartialEq, Debug)]
pub enum Sensor {
    /// Main.
    Ov64b40,
    /// Front.
    Ov16a1q,
    /// Shipping K10A macro.
    Gc02m1,
    /// Alternate macro, only on an explicitly described DT endpoint.
    Ov02b10(u16),
    /// Wide.
    Imx355,
}
use Sensor::*;
/// Shipping K10A configuration.
pub const SENSORS: [Sensor; 4] = [Ov64b40, Ov16a1q, Gc02m1, Imx355];
impl Sensor {
    /// Vendor HAL identification string.
    pub fn name(self) -> &'static str {
        match self {
            Ov64b40 => "ov64b40sunny_mipi_raw",
            Ov16a1q => "ov16a1qofilm_mipi_raw",
            Gc02m1 => "gc02m1sunny_mipi_raw",
            Ov02b10(_) => "ov02b10_mipi_raw",
            Imx355 => "imx355sunny_mipi_raw",
        }
    }
    /// Sensor ID, first ID register and 7-bit bus address.
    pub fn descriptor(self) -> (u16, u16, u16) {
        match self {
            Ov64b40 => (0x6442, 0x300b, 0x10),
            Ov16a1q => (0x1641, 0x300b, 0x10),
            Gc02m1 => (0x02e0, 0xf0, 0x37),
            Ov02b10(addr) => (0x2b, 2, addr),
            Imx355 => (0x355, 0x16, 0x1a),
        }
    }
    fn short(self) -> bool {
        matches!(self, Gc02m1 | Ov02b10(_))
    }
    /// Compare both bytes in bus order.
    pub fn identify(self, bus: &mut impl I2cBus) -> Result {
        let (id, reg, addr) = self.descriptor();
        let mut raw = [0; 2];
        for (i, out) in raw.iter_mut().enumerate() {
            let bytes = (reg + i as u16).to_be_bytes();
            bus.write_read(
                addr,
                &bytes[usize::from(self.short())..],
                core::slice::from_mut(out),
            )?;
        }
        if u16::from_be_bytes(raw) != id {
            return Err(Error::NoDev);
        }
        Ok(())
    }
    /// Apply packed vendor register words, delaying after software reset.
    pub fn table(self, bus: &mut (impl I2cBus + Delay), words: &[u32]) -> Result {
        for &word in words {
            bus.write(
                self.descriptor().2,
                &word.to_be_bytes()[1 + usize::from(self.short())..],
            )?;
            if matches!(self, Ov64b40 | Ov16a1q) && word >> 8 == 0x103 {
                bus.delay_us(5000)
            }
        }
        Ok(())
    }
    /// Enable or stop frame output without reprogramming the mode.
    pub fn stream(self, bus: &mut (impl I2cBus + Delay), on: bool) -> Result {
        match self {
            Gc02m1 => self.table(bus, &[0xfe00, if on { 0x3e90 } else { 0x3e00 }]),
            Ov02b10(_) => self.table(bus, &[0xfd03, 0xfb00 | u32::from(on)]),
            _ => self.table(bus, &[0x010000 | u32::from(on)]),
        }
    }
}

/// OV02B10 24 MHz RAW10 1600x1200. Register data from Rockchip Electronics
/// (2020, GPL-2.0), drivers/media/i2c/ov02b10.c, develop-6.1.
/// Stream-on is intentionally separate, just like the shipping macro sensor.
pub const OV02B10_INIT: &[u32] = &[
    0xfc01, 0xfd00, 0xfd00, 0x2402, 0x2506, 0x2903, 0x2a34, 0x1e17, 0x3307, 0x3507, 0x4a0c, 0x3a05,
    0x3b02, 0x3e00, 0x4601, 0x6d03, 0xfd01, 0x0e02, 0x0f1a, 0x1800, 0x22ff, 0x2302, 0x172c, 0x1920,
    0x1b06, 0x1c04, 0x2003, 0x3001, 0x3301, 0x310a, 0x3209, 0x3801, 0x3901, 0x3a01, 0x3b01, 0x4f04,
    0x4e05, 0x5001, 0x350c, 0x452a, 0x462a, 0x472a, 0x482a, 0x4a2c, 0x4b2c, 0x4c2c, 0x4d2c, 0x563a,
    0x570a, 0x5824, 0x5920, 0x5a0a, 0x5bff, 0x370a, 0x420e, 0x6890, 0x69cd, 0x6a8f, 0x7c0a, 0x7d0a,
    0x7e0a, 0x7f08, 0x8314, 0x8414, 0x8614, 0x8707, 0x880f, 0x9402, 0x98d1, 0xfe02, 0xfd03, 0x976c,
    0x9860, 0x9960, 0x9a6c, 0xa140, 0xaf04, 0xb140, 0xae0d, 0x885b, 0x897c, 0xb405, 0x8c40, 0x8e40,
    0x9040, 0x9240, 0x9b46, 0xac40, 0xfd00, 0x5a15, 0x7401, 0xfd00, 0x5040, 0x52b0, 0xfd01, 0x0370,
    0x0510, 0x0720, 0x09b0, 0xfd03, 0xc201, 0xfb00,
];

/// Repeated-start reads, limited to four bytes per transfer on this adapter.
pub fn calibration(bus: &mut impl I2cBus, slot: usize, offset: u32, bytes: &mut [u8]) -> Result {
    let addr = *[0x51, 0x51, 0x52, 0x50].get(slot).ok_or(Error::Invalid)?;
    if bytes.is_empty() || offset >= 16384 || bytes.len() > 16384 - offset as usize {
        return Err(Error::Invalid);
    }
    for (pos, chunk) in (offset..16384).step_by(4).zip(bytes.chunks_mut(4)) {
        bus.write_read(addr, &(pos as u16).to_be_bytes(), chunk)?;
    }
    Ok(())
}

/// Voice coil actuator fitted to the main module.
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Motor {
    /// Sunny or Ofilm lens.
    Dw9800v,
    /// GT advanced mode with separate MSB and LSB writes.
    Gt9772,
}
/// A ten-bit focus position.
#[derive(Clone, Copy, Eq, PartialEq, Debug)]
pub struct Position(u16);
impl Position {
    /// Reject out-of-range requests before narrowing.
    pub fn new(value: usize) -> Result<Self> {
        if value > 1023 {
            return Err(Error::Invalid);
        }
        Ok(Self(value as u16))
    }
    /// HAL units.
    pub fn value(self) -> u32 {
        u32::from(self.0)
    }
}
impl Motor {
    /// Select the module vendor's damping profile.
    pub fn init(self, bus: &mut (impl I2cBus + Delay)) -> Result<Position> {
        if self == Self::Gt9772 {
            bus.write(12, &[0xed, 0xab])?;
        } else {
            let mut vendor = [1];
            let ofilm = calibration(bus, 0, 1, &mut vendor).is_ok() && vendor[0] == 7;
            for cmd in [
                [2, 1],
                [2, 0],
                [2, 2],
                [6, 0x80],
                [7, if ofilm { 0x6f } else { 0x66 }],
            ] {
                bus.write(12, &cmd)?;
                if cmd == [2, 0] {
                    bus.delay_us(2000)
                }
            }
            if ofilm {
                bus.write(12, &[16, 1])?
            }
            bus.delay_us(2000);
        }
        let mut pos = [0; 2];
        if bus.write_read(12, &[3], &mut pos[..1]).is_err()
            || bus.write_read(12, &[4], &mut pos[1..]).is_err()
        {
            return Ok(Position(0));
        }
        Ok(Position(u16::from_be_bytes(pos) & 1023))
    }
    /// Program a checked target position.
    pub fn move_to(self, bus: &mut impl I2cBus, pos: Position) -> Result {
        let [hi, lo] = pos.0.to_be_bytes();
        match self {
            Self::Dw9800v => bus.write(12, &[3, hi, lo]),
            Self::Gt9772 => {
                bus.write(12, &[3, hi])?;
                bus.write(12, &[4, lo])
            }
        }
    }
    /// Ramp to center before sleep.
    pub fn park(self, bus: &mut (impl I2cBus + Delay), mut pos: Position) -> Result {
        while pos.0.abs_diff(512) > 50 {
            pos.0 = if pos.0 > 800 {
                800
            } else if pos.0 > 512 {
                pos.0 - 50
            } else {
                pos.0 + 50
            };
            self.move_to(bus, pos)?;
            bus.delay_us(3000);
        }
        self.move_to(bus, Position(512))?;
        bus.delay_us(2000);
        if self == Self::Dw9800v {
            bus.write(12, &[2, 1])?
        }
        Ok(())
    }
}

impl Sensor {
    fn ov_group(self, bus: &mut (impl I2cBus + Delay), lines: u32, shutter: u32) -> Result {
        let group = u32::from(self == Ov64b40 && shutter != 0);
        self.table(bus, &[0x320800 | group])?;
        if self == Ov64b40 {
            self.table(bus, &[0x384000 | ((lines >> 16) & 255)])?
        }
        self.table(
            bus,
            &[0x380e00 | ((lines >> 8) & 255), 0x380f00 | (lines & 255)],
        )?;
        if shutter != 0 {
            self.table(
                bus,
                &[
                    0x350000 | (shutter >> 16),
                    0x350100 | ((shutter >> 8) & 255),
                    0x350200 | (shutter & 255),
                ],
            )?
        }
        self.table(bus, &[0x320810 | group, 0x3208a0 | group])
    }
    fn imx_group(self, bus: &mut (impl I2cBus + Delay), words: &[u32]) -> Result {
        self.table(bus, &[0x010401])?;
        let result = self.table(bus, words);
        result.and(self.table(bus, &[0x010400]))
    }
    /// Respect the active mode's minimum frame length and part-specific margin.
    pub fn shutter(self, bus: &mut (impl I2cBus + Delay), value: u32, minimum: u16) -> Result<u32> {
        self.expose(bus, value, u32::from(minimum))
            .map(|(exposure, _)| exposure)
    }
    fn expose(
        self,
        bus: &mut (impl I2cBus + Delay),
        value: u32,
        minimum: u32,
    ) -> Result<(u32, u32)> {
        let mut frame = minimum;
        let exposure = match self {
            Ov64b40 => value.clamp(8, 0xffffe9 - 24) & !1,
            Ov16a1q => value.clamp(8, 0x7fe1),
            Gc02m1 => value.clamp(4, 0x3fff - 16),
            Imx355 => value.clamp(20, 0xffff - 10),
            Ov02b10(_) => value.clamp(1, 0xffff),
        };
        let hi = (exposure >> 8) & 255;
        let lo = exposure & 255;
        match self {
            Ov02b10(_) => self.table(bus, &[0xfd01, 0x0e00 | hi, 0x0f00 | lo, 0xfe02])?,
            Gc02m1 => {
                frame = self.frame(bus, (exposure + 16).max(minimum))?;
                self.table(bus, &[0x0300 | hi, 0x0400 | lo])?
            }
            Imx355 => {
                let lines = (exposure + 10).max(minimum);
                frame = lines;
                self.imx_group(
                    bus,
                    &[
                        0x306000,
                        0x034000 | (lines >> 8),
                        0x034100 | (lines & 255),
                        0x020200 | hi,
                        0x020300 | lo,
                    ],
                )?
            }
            Ov64b40 | Ov16a1q => {
                let lines = if self == Ov64b40 {
                    (exposure + 24).max(minimum) & !1
                } else {
                    ((exposure + 8)
                        .max(minimum)
                        .checked_add(1)
                        .ok_or(Error::Range)?
                        & !1)
                        .checked_sub(exposure.saturating_sub(0x2000))
                        .ok_or(Error::Range)?
                };
                frame = lines;
                self.ov_group(bus, lines, 0)?;
                self.ov_group(bus, lines, exposure)?
            }
        }
        Ok((exposure, frame))
    }
    /// Program the frame length in sensor lines.
    pub fn frame(self, bus: &mut (impl I2cBus + Delay), value: u32) -> Result<u32> {
        let lines = value.clamp(1, if self == Gc02m1 { 0x3fff } else { 0xffff });
        let hi = lines >> 8;
        let lo = lines & 255;
        match self {
            Ov02b10(_) => {
                let blank = lines.saturating_sub(1212);
                self.table(
                    bus,
                    &[
                        0xfd01,
                        0x1400 | (blank >> 8),
                        0x1500 | (blank & 255),
                        0xfe02,
                    ],
                )?
            }
            Gc02m1 => self.table(bus, &[0xfe00, 0x4100 | hi, 0x4200 | lo])?,
            Imx355 => self.imx_group(bus, &[0x034000 | hi, 0x034100 | lo])?,
            Ov64b40 | Ov16a1q => self.ov_group(bus, lines, 0)?,
        }
        Ok(lines)
    }
    /// Convert HAL gain (64 = unity) to analog and digital gain codes.
    pub fn gain(self, bus: &mut (impl I2cBus + Delay), value: u32) -> Result<u32> {
        let gain = value.clamp(
            64,
            match self {
                Gc02m1 => 768,
                Ov64b40 => 992,
                _ => 1024,
            },
        );
        match self {
            Ov02b10(_) => self.table(bus, &[0xfd01, 0x2200 | (gain / 4).min(255), 0xfe02])?,
            Gc02m1 => {
                const AGC: [u32; 16] = [
                    1024, 1536, 2035, 2519, 3165, 3626, 4147, 4593, 5095, 5697, 6270, 6714, 7210,
                    7686, 8214, 10337,
                ];
                let (index, &base) = AGC
                    .iter()
                    .enumerate()
                    .rev()
                    .find(|(_, v)| **v <= gain * 16)
                    .ok_or(Error::Invalid)?;
                let digital = (gain * 16384).checked_div(base).ok_or(Error::Invalid)?;
                self.table(
                    bus,
                    &[
                        0xfe00,
                        0xb600 | index as u32,
                        0xb100 | (digital >> 8),
                        0xb200 | (digital & 255),
                    ],
                )?
            }
            Imx355 => {
                let reg = 1024 - 65536u32.checked_div(gain).ok_or(Error::Invalid)?;
                self.imx_group(bus, &[0x020400 | (reg >> 8), 0x020500 | (reg & 255)])?
            }
            Ov64b40 | Ov16a1q => {
                let analog = gain.min(992) * 4;
                let digital = if gain > 992 {
                    (gain * 1024 / 992) << 6
                } else {
                    0x10000
                };
                self.table(
                    bus,
                    &[
                        0x350800 | (analog >> 8),
                        0x350900 | (analog & 255),
                        0x350a00 | (digital >> 16),
                        0x350b00 | ((digital >> 8) & 255),
                        0x350c00 | (digital & 255),
                    ],
                )?
            }
        }
        Ok(gain)
    }
}

/// HAL feature argument widths, including the short PDAF selector.
pub fn feature_size(number: u32) -> u32 {
    match number {
        3093 => 2,
        3002 | 3003 | 3004 | 3006 | 3042 | 3063 | 3079 | 3080 | 3125 | 3251 => 4,
        3133 | 3134 | 3137 => 24,
        _ => 16,
    }
}
/// Per-open timing, committed only after the corresponding I2C writes.
#[derive(Default, Clone, Copy)]
pub struct Session {
    /// Current scenario index.
    pub scenario: usize,
    /// Mode table and live pattern verified.
    pub mode_set: bool,
    /// Sensor output enabled.
    pub streaming: bool,
    /// Last programmed frame length.
    pub frame_lines: u32,
    /// HAL frame rate in tenths of a frame per second.
    pub fps: u32,
    pdaf: u16,
    video_mode: usize,
    min_lines: u32,
}
impl Session {
    /// A shorter frame waits for the next safe shutter update.
    pub fn floor(
        &mut self,
        sensor: Sensor,
        bus: &mut (impl I2cBus + Delay),
        scenario: usize,
        rate: u64,
        mode: (u32, u32, u32),
    ) -> Result {
        let (period, pclk, fps10) = mode;
        if rate > 2400 || scenario >= 20 {
            return Err(Error::Invalid);
        }
        if !matches!(sensor, Ov64b40 | Ov16a1q) || (fps10 < 600 && scenario != 2) {
            return Ok(());
        }
        if period & 65535 == 0 || fps10 == 0 {
            return Err(Error::Invalid);
        }
        let mut lines = period >> 16;
        if let Some(n) = pclk.checked_div(rate as u32) {
            lines = lines.max(
                n.checked_mul(10)
                    .ok_or(Error::Range)?
                    .checked_div(period & 65535)
                    .ok_or(Error::Invalid)?,
            );
        }
        lines = lines.checked_add(1).ok_or(Error::Range)? & !1;
        if lines > if sensor == Ov64b40 { 0xffffe9 } else { 0x7fe9 } {
            return Err(Error::Range);
        }
        if self.mode_set && self.scenario == scenario && lines > self.frame_lines {
            sensor.ov_group(bus, lines, 0)?;
            self.frame_lines = lines;
        }
        self.video_mode = scenario;
        self.min_lines = lines;
        Ok(())
    }
    /// Apply the native KD_FEATURE scalar in its owning session.
    pub fn setting(
        &mut self,
        sensor: Sensor,
        bus: &mut (impl I2cBus + Delay),
        number: u32,
        value: u32,
        minimum: u32,
    ) -> Result {
        match number {
            3004 => {
                if minimum == 0 {
                    return Err(Error::Invalid);
                }
                let floor =
                    if self.scenario == self.video_mode && !(sensor == Ov16a1q && value > 0x2000) {
                        minimum.max(self.min_lines)
                    } else {
                        minimum
                    };
                self.frame_lines = sensor.expose(bus, value, floor)?.1;
            }
            3006 => {
                sensor.gain(bus, value)?;
            }
            3080 if value == 0 => (),
            3093 if value == 0 || sensor == Ov64b40 => self.pdaf = value as u16,
            3251 => self.frame_lines = sensor.frame(bus, value)?,
            _ => return Err(Error::Errno(-95)),
        }
        Ok(())
    }
}
/// Factory PDC payload. Cache only complete, non-uniform reads.
pub struct Pdc {
    bytes: [u8; 720],
    valid: bool,
}
impl Pdc {
    /// Read on first use and replay after every sensor reset.
    pub fn apply(&mut self, bus: &mut (impl I2cBus + Delay)) -> Result {
        if !self.valid {
            let mut vendor = [0];
            calibration(bus, 0, 1, &mut vendor)?;
            let offset = match vendor[0] {
                1 => 0x12d2,
                7 => 0x1e2c,
                _ => return Err(Error::NoDev),
            };
            calibration(bus, 0, offset, &mut self.bytes)?;
            if self.bytes.iter().all(|v| *v == self.bytes[0]) {
                return Err(Error::Errno(-61));
            }
            self.valid = true;
        }
        for (addr, &value) in (0x5f80u32..).zip(&self.bytes) {
            Ov64b40.table(bus, &[(addr << 8) | u32::from(value)])?;
        }
        Ok(())
    }
}
/// Addressable bytes in each calibration device.
pub const EEPROM_SIZE: i64 = 16384;
/// Check a bounded read, including zero bytes at EOF.
pub fn eeprom_range(pos: i64, len: usize) -> bool {
    (0..=EEPROM_SIZE).contains(&pos) && len <= (EEPROM_SIZE - pos) as usize
}
/// Whether a phase detection descriptor exists.
pub fn pdaf(slot: u32, scenario: usize) -> bool {
    slot == 0 && scenario < 20 && 0x4b7 & (1u32 << scenario) != 0
}
/// 115 native little-endian words, including unused pairs and crop entries.
pub fn pd_info(scenario: usize) -> [u32; 115] {
    let video = matches!(scenario, 2 | 7);
    let y = if video { 4 } else { 16 };
    let mut info = [0; 115];
    info[..7].copy_from_slice(&[40, y, 16, 16, 8, 8, 4]);
    for (i, x) in [47, 55, 43, 51, 47, 55, 43, 51].into_iter().enumerate() {
        for (start, x) in [(7, x), (39, x - 1)] {
            info[start + i * 2] = x;
            info[start + i * 2 + 1] = y + 2 + 4 * (i as u32 / 2);
        }
    }
    info[72] = 284;
    info[73] = if video { 162 } else { 215 };
    info
}
/// Rear binning ratio selected by the second HAL word.
pub fn binning(scenario: u64) -> Result<u32> {
    match scenario {
        8 => Ok(1000),
        3 | 6 => Ok(2940),
        0..20 => Ok(1470),
        _ => Err(Error::Invalid),
    }
}
/// Legacy sensors report an absent VC_INFO2 descriptor.
pub const VC2: [u16; 61] = [0; 61];

#[cfg(test)]
#[path = "../../camera/chopin_cam_sensor/sensor_info.rs"]
mod sensor_info;
#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::{Access, MockI2c, MockRegmap};
    use std::{vec, vec::Vec};
    #[derive(Default)]
    struct Mock {
        events: Vec<(Step, bool)>,
        delays: Vec<u32>,
        fail: Option<(Step, bool)>,
        bus: MockI2c,
        top: MockRegmap,
    }
    impl PowerIo for Mock {
        fn apply(&mut self, step: Step, on: bool) -> Result {
            self.events.push((step, on));
            if self.fail == Some((step, on)) {
                Err(Error::Io)
            } else {
                Ok(())
            }
        }
    }
    impl Delay for Mock {
        fn delay_us(&mut self, us: u32) {
            self.delays.push(us)
        }
    }
    impl Regmap for Mock {
        fn read(&mut self, r: u32) -> Result<u32> {
            self.top.read(r)
        }
        fn write(&mut self, r: u32, v: u32) -> Result {
            self.top.write(r, v)
        }
        fn update_bits(&mut self, _: u32, _: u32, _: u32) -> Result {
            panic!("No shared register RMW")
        }
    }
    impl I2cBus for Mock {
        fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> Result {
            if rx.is_empty() {
                self.bus.replies.push_front(Ok(vec![]))
            }
            self.bus.write_read(addr, tx, rx)
        }
    }
    #[test]
    fn display_rail_is_unrepresentable() {
        assert_eq!(CameraRail::from_indices(2, 2), None);
        assert_eq!(CameraRail::from_indices(3, 1), None);
        for rail in [
            MainCore,
            MainAnalog,
            FrontCore,
            FrontAnalog,
            SharedAnalog,
            WideCore,
            Focus,
        ] {
            let (chip, ldo, uv) = rail.channel();
            assert_ne!((chip, ldo), (2, 2));
            assert_eq!(CameraRail::from_indices(chip, ldo), Some(rail));
            assert_eq!(
                uv,
                match ldo {
                    1 => 1_200_000,
                    2 => 1_104_000,
                    _ => 2_800_000,
                }
            );
        }
    }
    #[test]
    fn four_channels_reverse_and_idempotent() {
        let expected = [
            [Io, Rail(MainAnalog), Rail(MainCore), Clock, Reset],
            [Io, Rail(FrontCore), Rail(FrontAnalog), Clock, Reset],
            [Io, Pdn, Rail(SharedAnalog), Clock, Reset],
            [Rail(SharedAnalog), Rail(WideCore), Io, Clock, Reset],
        ];
        for (cfg, steps) in CHANNELS.iter().zip(expected) {
            let mut p = Power::Off;
            let mut hw = Mock::default();
            p.up(cfg, &mut hw).unwrap();
            p.up(cfg, &mut hw).unwrap();
            assert_eq!(p, Power::On);
            p.down(cfg, &mut hw).unwrap();
            assert_eq!(p, Power::Off);
            assert_eq!(hw.events[..5], steps.map(|s| (s, true)));
            assert!(hw.events[5..]
                .iter()
                .copied()
                .eq(steps.into_iter().rev().map(|s| (s, false))));
        }
    }
    #[test]
    fn macro_gpio_and_partial_clock_rollback() {
        let mut hw = Mock {
            fail: Some((Clock, true)),
            ..Default::default()
        };
        let mut p = Power::Off;
        assert_eq!(p.up(&CHANNELS[2], &mut hw), Err(Error::Io));
        assert_eq!(
            hw.events,
            [
                (Io, true),
                (Pdn, true),
                (Rail(SharedAnalog), true),
                (Clock, true),
                (Clock, false),
                (Rail(SharedAnalog), false),
                (Pdn, false),
                (Io, false)
            ]
        );
        assert_eq!(hw.delays, [1000, 1000, 2000, 1000, 1000, 1000, 1000]);
        assert_eq!(p, Power::Off);
    }
    #[test]
    fn failed_vote_is_not_released_and_failed_release_is_retried() {
        let mut hw = Mock {
            fail: Some((Rail(MainCore), true)),
            ..Default::default()
        };
        let mut p = Power::Off;
        let cfg = &CHANNELS[0];
        assert!(p.up(cfg, &mut hw).is_err());
        assert_eq!(hw.events[3..], [(Rail(MainAnalog), false), (Io, false)]);
        hw.fail = Some((Rail(MainCore), false));
        p.up(cfg, &mut hw).unwrap();
        assert!(p.down(cfg, &mut hw).is_err());
        hw.events.clear();
        hw.fail = None;
        p.down(cfg, &mut hw).unwrap();
        assert_eq!(hw.events, [(Rail(MainCore), false)]);
    }
    #[test]
    fn mclk_24mhz_uses_front_update2_and_preserves_neighbors() {
        let mut hw = Mock::default();
        hw.top.0.regs.insert(0x100, 0xa501ff);
        CHANNELS[1].mclk(&mut hw, true).unwrap();
        assert_eq!(
            hw.top.0.log[..5],
            [
                Access::Write(0x104, 0x8000),
                Access::Write(0x108, 0x700),
                Access::Write(0x104, 0x100),
                Access::Write(0x108, 0x8000),
                Access::Write(12, 1)
            ]
        );
        assert_eq!(hw.delays, [10]);
        assert_eq!(CHANNELS[1].mclk(&mut hw, false), Err(Error::Io));
    }
    #[test]
    fn part_ids_and_register_widths() {
        for (sensor, addr, reg, id) in [
            (Ov64b40, 0x10, vec![0x30, 11], 0x6442u16),
            (Ov16a1q, 0x10, vec![0x30, 11], 0x1641),
            (Imx355, 0x1a, vec![0, 22], 0x355),
            (Gc02m1, 0x37, vec![0xf0], 0x2e0),
            (Ov02b10(0x3c), 0x3c, vec![2], 43),
        ] {
            let mut bus = MockI2c::default();
            bus.replies.extend(id.to_be_bytes().map(|x| Ok(vec![x])));
            sensor.identify(&mut bus).unwrap();
            assert_eq!(bus.log[0], (addr, reg, 1));
            bus.replies.extend([Ok(vec![0]), Ok(vec![0])]);
            assert_eq!(sensor.identify(&mut bus), Err(Error::NoDev));
        }
    }
    #[test]
    fn eeprom_repeated_start_and_bounds() {
        let mut bus = MockI2c::default();
        bus.replies.extend([Ok(vec![1, 2, 3, 4]), Ok(vec![5])]);
        let mut raw = [0; 5];
        calibration(&mut bus, 2, 16379, &mut raw).unwrap();
        assert_eq!(raw, [1, 2, 3, 4, 5]);
        assert_eq!(
            bus.log,
            [(0x52, vec![63, 251], 4), (0x52, vec![63, 255], 1)]
        );
        assert_eq!(
            calibration(&mut bus, 2, 16380, &mut raw),
            Err(Error::Invalid)
        );
    }
    #[test]
    fn focus_vendor_init_move_and_park() {
        let mut hw = Mock::default();
        hw.bus
            .replies
            .extend([Ok(vec![7]), Ok(vec![2]), Ok(vec![0])]);
        let dw = Motor::Dw9800v;
        assert_eq!(dw.init(&mut hw).unwrap().value(), 512);
        assert_eq!(hw.bus.log[5].1, [7, 0x6f]);
        assert_eq!(hw.bus.log[6].1, [16, 1]);
        assert!(Position::new(1024).is_err());
        dw.park(&mut hw, Position::new(600).unwrap()).unwrap();
        assert_eq!(
            hw.bus.log[9..],
            [
                (12, vec![3, 2, 38], 0),
                (12, vec![3, 2, 0], 0),
                (12, vec![2, 1], 0)
            ]
        );
        hw.bus.log.clear();
        Motor::Gt9772
            .move_to(&mut hw, Position::new(1023).unwrap())
            .unwrap();
        assert_eq!(hw.bus.log, [(12, vec![3, 3], 0), (12, vec![4, 255], 0)]);
    }

    #[test]
    fn gain_and_shutter_are_part_specific() {
        let mut hw = Mock::default();
        assert_eq!(Ov64b40.gain(&mut hw, 64), Ok(64));
        assert_eq!(hw.bus.log[0].1, [0x35, 8, 1]);
        hw.bus.log.clear();
        assert_eq!(Gc02m1.gain(&mut hw, 64), Ok(64));
        assert_eq!(hw.bus.log[1].1, [0xb6, 0]);
        assert_eq!(hw.bus.log[2].1, [0xb1, 4]);
        hw.bus.log.clear();
        assert_eq!(Imx355.shutter(&mut hw, 1000, 500), Ok(1000));
        assert_eq!(hw.bus.log[0].1, [1, 4, 1]);
        assert_eq!(hw.bus.log[3].1, [3, 0x41, 0xf2]);
        assert_eq!(hw.bus.log[6].1, [1, 4, 0]);
    }

    #[test]
    fn kd_controls_and_per_open_video_floor() {
        let mut hw = Mock::default();
        let mut s = Session {
            mode_set: true,
            scenario: 2,
            frame_lines: 3000,
            ..Session::default()
        };
        for n in [3004, 3006, 3080, 3042, 3079] {
            assert_eq!(feature_size(n), 4)
        }
        assert_eq!(feature_size(3093), 2);
        assert_eq!(feature_size(3058), 16);
        let mode = ((3000 << 16) | 1000, 120_000_000, 300);
        s.floor(Ov64b40, &mut hw, 2, 150, mode).unwrap();
        assert_eq!(s.frame_lines, 8000);
        assert!(hw.bus.log.iter().any(|(_, v, _)| v == &[0x38, 0x0e, 0x1f]));
        hw.bus.log.clear();
        s.setting(Ov64b40, &mut hw, 3004, 101, 3000).unwrap();
        assert_eq!(s.frame_lines, 8000);
        assert!(hw.bus.log.iter().any(|(_, v, _)| v == &[0x35, 2, 100]));
        s.setting(Ov64b40, &mut hw, 3006, 128, 3000).unwrap();
        assert!(hw.bus.log.iter().any(|(_, v, _)| v == &[0x35, 8, 2]));
        hw.bus.log.clear();
        s.floor(Ov64b40, &mut hw, 2, 300, mode).unwrap();
        assert!(hw.bus.log.is_empty());
        assert_eq!(s.frame_lines, 8000);
        s.setting(Ov64b40, &mut hw, 3004, 100, 3000).unwrap();
        assert_eq!(s.frame_lines, 4000);
        s.scenario = 1;
        s.setting(Ov64b40, &mut hw, 3004, 100, 3000).unwrap();
        assert_eq!(s.frame_lines, 3000);
        assert_eq!(
            s.floor(Ov64b40, &mut hw, 2, 2401, mode),
            Err(Error::Invalid)
        );
        for n in [3005, 3007, 3080, 3093] {
            assert!(s.setting(Ov16a1q, &mut hw, n, 1, 3000).is_err())
        }
        s.setting(Ov64b40, &mut hw, 3093, 2, 3000).unwrap();
        assert_eq!(s.pdaf, 2);
        let mut front = Session {
            scenario: 2,
            ..Session::default()
        };
        front.floor(Ov16a1q, &mut hw, 2, 100, mode).unwrap();
        front.setting(Ov16a1q, &mut hw, 3004, 9000, 3000).unwrap();
        assert_eq!(front.frame_lines, 8200);
    }

    #[test]
    fn virtual_channels_pdaf_and_binning_wire_data() {
        use sensor_info::*;
        assert_eq!(SENSOR_METADATA.len(), 4);
        let m = SENSOR_MODES[0][0];
        assert_eq!(
            (m.fps10, m.mipi, m.pclk, m.period),
            (300, 630370000, 115200000, 238289952)
        );
        assert_eq!(m.crop[14..], [4624, 3472]);
        for (idx, height, pd_height) in [(0, 3472, 860), (2, 2600, 648)] {
            let vc = SENSOR_VC[0][idx];
            assert_eq!(size_of_val(&vc), 60);
            assert_eq!(&vc[6..10], &[0, 43, 4624, height]);
            assert_eq!(&vc[14..18], &[1, 43, 1136, pd_height]);
        }
        assert_eq!(size_of_val(&VC2), 122);
        assert!(VC2.iter().all(|&x| x == 0));
        for n in [3082, 3124, 3086, 3089, 3131] {
            assert_eq!(feature_size(n), 16)
        }
        for i in 0..20 {
            assert_eq!(pdaf(0, i), matches!(i, 0 | 1 | 2 | 4 | 5 | 7 | 10));
            assert!(!pdaf(1, i));
        }
        for (i, y, h) in [(0, 16, 215), (2, 4, 162), (7, 4, 162)] {
            let d = pd_info(i);
            assert_eq!(size_of_val(&d), 460);
            assert_eq!(&d[..9], &[40, y, 16, 16, 8, 8, 4, 47, y + 2]);
            assert_eq!(&d[53..55], &[50, y + 14]);
            assert_eq!(&d[71..75], &[0, 284, h, 0]);
            assert!(d[75..].iter().all(|&x| x == 0));
        }
        for (i, ratio) in [(8, 1000), (3, 2940), (6, 2940), (0, 1470)] {
            assert_eq!(binning(i), Ok(ratio))
        }
        assert!(binning(20).is_err());
    }
    #[test]
    fn eeprom_bounds_and_hal_node_selection() {
        assert!(eeprom_range(0, 16384));
        assert!(eeprom_range(16383, 1));
        assert!(eeprom_range(16384, 0));
        for (pos, len) in [
            (i64::MIN, 0),
            (-1, 0),
            (0, 16385),
            (1, usize::MAX),
            (16383, 2),
            (16384, 1),
            (16385, 0),
            (i64::MAX, 0),
        ] {
            assert!(!eeprom_range(pos, len));
        }
        // The HAL switches protocols on mere existence of the legacy node.
        let driver = include_str!("../../camera/chopin_cam_sensor/lib.rs");
        let nodes = include_str!("../../camera/chopin_cam_sensor/eeprom.rs");
        assert!(driver.contains("eeprom::register("));
        assert!(!driver.contains("CAM_CAL_DRV") && !nodes.contains("CAM_CAL_DRV"));
        for slot in 0..4 {
            assert!(nodes.contains(&std::format!("c\"camera_eeprom{slot}\"")));
        }
    }
    #[test]
    fn calibration_nodes_and_factory_pdc_cache() {
        for (slot, addr) in [0x51, 0x51, 0x52, 0x50].into_iter().enumerate() {
            let mut hw = Mock::default();
            hw.bus.replies.push_back(Ok(vec![1]));
            calibration(&mut hw, slot, 16383, &mut [0]).unwrap();
            assert_eq!(hw.bus.log[0], (addr, vec![63, 255], 1));
            assert!(calibration(&mut hw, slot, 16383, &mut [0; 2]).is_err());
        }
        for (vendor, offset) in [(1, 0x12d2u16), (7, 0x1e2c)] {
            let mut pdc = Pdc {
                bytes: [0; 720],
                valid: false,
            };
            let mut hw = Mock::default();
            hw.bus.replies.push_back(Ok(vec![vendor]));
            for _ in 0..180 {
                hw.bus.replies.push_back(Ok(vec![1, 2, 3, 4]));
            }
            pdc.apply(&mut hw).unwrap();
            assert_eq!(hw.bus.log[1], (0x51, offset.to_be_bytes().to_vec(), 4));
            assert_eq!(hw.bus.log[181].1, [0x5f, 0x80, 1]);
            assert_eq!(hw.bus.log[900].1, [0x62, 0x4f, 4]);
            hw.bus.log.clear();
            pdc.apply(&mut hw).unwrap();
            assert_eq!(hw.bus.log.len(), 720);
        }
        let mut pdc = Pdc {
            bytes: [0; 720],
            valid: false,
        };
        let mut hw = Mock::default();
        hw.bus.replies.push_back(Ok(vec![5]));
        assert_eq!(pdc.apply(&mut hw), Err(Error::NoDev));
        hw.bus.replies.push_back(Ok(vec![1]));
        for _ in 0..180 {
            hw.bus.replies.push_back(Ok(vec![0; 4]));
        }
        assert_eq!(pdc.apply(&mut hw), Err(Error::Errno(-61)));
        assert!(!pdc.valid);
    }
}
