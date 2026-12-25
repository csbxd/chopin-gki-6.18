// SPDX-License-Identifier: GPL-2.0-only
use crate::{
    cam_sensor::{self as hw, Sensor, Session, OV02B10_INIT},
    hw_traits::{Delay, HwError, HwResult, I2cBus},
    kmi::{
        self,
        i2c::{self, i2c_msg},
    },
    sensor_info::SENSOR_MODES,
    tables,
};
use core::ptr;
use kernel::bindings as b;

#[derive(Default)]
pub(crate) struct Bus {
    pub(crate) adapter: *mut i2c::i2c_adapter,
    buffer: *mut u8,
}
impl Bus {
    pub(crate) unsafe fn allocate(&mut self, dev: *mut b::device) -> kernel::error::Result {
        self.buffer = unsafe { kmi::platform::devm_kzalloc(dev, 16, b::GFP_KERNEL) }.cast();
        if self.buffer.is_null() {
            return Err(kernel::error::code::ENOMEM);
        }
        Ok(())
    }
}
impl Delay for Bus {
    fn delay_us(&mut self, us: u32) {
        if us != 0 {
            unsafe {
                b::usleep_range_state(
                    us as _,
                    us.saturating_add(500) as _,
                    b::TASK_UNINTERRUPTIBLE,
                )
            }
        }
    }
}
impl I2cBus for Bus {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        if self.buffer.is_null()
            || self.adapter.is_null()
            || tx.is_empty()
            || tx.len() > 8
            || rx.len() > 8
        {
            return Err(HwError::Invalid);
        }
        // SAFETY: one devm allocation per slot, serialized until remove.
        unsafe {
            ptr::copy_nonoverlapping(tx.as_ptr(), self.buffer, tx.len());
            let read = self.buffer.add(8);
            let mut msgs = [
                i2c_msg {
                    addr,
                    flags: 0,
                    len: tx.len() as u16,
                    buf: self.buffer,
                },
                i2c_msg {
                    addr,
                    flags: 1,
                    len: rx.len() as u16,
                    buf: read,
                },
            ];
            let count = if rx.is_empty() { 1 } else { 2 };
            let rc = i2c::i2c_transfer(self.adapter, msgs.as_mut_ptr(), count);
            if rc != count {
                return Err(if rc < 0 {
                    HwError::Errno(rc)
                } else {
                    HwError::Io
                });
            }
            ptr::copy_nonoverlapping(read, rx.as_mut_ptr(), rx.len());
        }
        Ok(())
    }
}
pub(crate) fn program(sensor: Sensor, bus: &mut Bus, pdc: &mut hw::Pdc) -> HwResult {
    let words: &[u32] = match sensor {
        Sensor::Ov64b40 => &tables::INIT_OV64B40SUNNY,
        Sensor::Ov16a1q => &tables::INIT_OV16A1QOFILM,
        Sensor::Gc02m1 => &tables::INIT_GC02M1SUNNY,
        Sensor::Ov02b10(_) => OV02B10_INIT,
        Sensor::Imx355 => &tables::INIT_IMX355SUNNY,
    };
    sensor.table(bus, words)?;

    if sensor == Sensor::Ov64b40 {
        pdc.apply(bus)?;
    }
    bus.delay_us(1000);
    if !matches!(sensor, Sensor::Ov02b10(_)) {
        check(
            sensor,
            bus,
            if sensor == Sensor::Gc02m1 {
                0x3e00
            } else {
                0x010000
            },
        )?;
        if matches!(sensor, Sensor::Ov64b40 | Sensor::Ov16a1q) {
            timing(sensor, bus, words)?;
        }
    }
    Ok(())
}
fn check(sensor: Sensor, bus: &mut Bus, word: u32) -> HwResult {
    let addr = (word >> 8) as u16;
    let mut data = [0];
    bus.write_read(
        sensor.descriptor().2,
        &addr.to_be_bytes()[usize::from(sensor == Sensor::Gc02m1)..],
        &mut data,
    )?;
    if data[0] != word as u8 {
        return Err(HwError::Io);
    }
    Ok(())
}
fn timing(sensor: Sensor, bus: &mut Bus, words: &[u32]) -> HwResult<u32> {
    let regs: &[u32] = if sensor == Sensor::Imx355 {
        &[0x34c, 0x34d, 0x34e, 0x34f, 0x340, 0x341]
    } else {
        &[
            0x3808, 0x3809, 0x380a, 0x380b, 0x380c, 0x380d, 0x380e, 0x380f,
        ]
    };
    let mut lines = 0;
    for &addr in regs {
        let &word = words
            .iter()
            .rev()
            .find(|&&w| w >> 8 == addr)
            .ok_or(HwError::Invalid)?;
        check(sensor, bus, word)?;
        lines = ((lines << 8) | (word & 255)) & 65535;
    }
    Ok(lines)
}
const LIVE: [u32; 4] = [0x50c100, 0x508100, 0x8c10, 0x060100];
fn set_mode(
    sensor: Sensor,
    bus: &mut Bus,
    state: &mut Session,
    slot: usize,
    scenario: usize,
) -> HwResult {
    let words = tables::MODE_TABLES
        .get(slot)
        .and_then(|m| m.get(scenario))
        .ok_or(HwError::Invalid)?;
    let &live = LIVE.get(slot).ok_or(HwError::Invalid)?;
    if state.streaming {
        return Err(HwError::Busy);
    }
    if state.mode_set && state.scenario == scenario {
        return Ok(());
    }
    state.mode_set = false;
    state.frame_lines = match sensor {
        Sensor::Ov02b10(_) => {
            sensor.stream(bus, false)?;
            1276
        }
        Sensor::Gc02m1 => {
            sensor.table(bus, &[0xfe00])?;
            check(sensor, bus, 0x3e00)?;
            sensor.table(bus, &[0xfe01, live])?;
            bus.delay_us(1000);
            check(sensor, bus, live).and(sensor.table(bus, &[0xfe00]))?;
            1276
        }
        _ => {
            check(sensor, bus, 0x010000)?;
            sensor.table(bus, words)?;
            bus.delay_us(800);
            let lines = timing(sensor, bus, words)?;
            sensor.table(bus, &[live])?;
            bus.delay_us(200);
            check(sensor, bus, live)?;
            lines
        }
    };
    state.scenario = scenario;
    state.mode_set = true;
    Ok(())
}
pub(crate) fn stream(
    sensor: Sensor,
    bus: &mut Bus,
    state: &mut Session,
    slot: usize,
    on: bool,
) -> HwResult {
    if on && !state.mode_set {
        set_mode(sensor, bus, state, slot, state.scenario)?;
    }
    if on == state.streaming {
        return Ok(());
    }
    let gc = sensor == Sensor::Gc02m1;
    if on && !matches!(sensor, Sensor::Ov02b10(_)) {
        if gc {
            sensor.table(bus, &[0xfe01])?;
        }
        let result = check(sensor, bus, *LIVE.get(slot).ok_or(HwError::Invalid)?);
        if gc {
            sensor.table(bus, &[0xfe00])?;
        }
        result?;
    }
    sensor.stream(bus, on)?;
    state.streaming = on;
    bus.delay_us(if gc && !on { 35000 } else { 800 });
    if !matches!(sensor, Sensor::Ov02b10(_)) {
        check(
            sensor,
            bus,
            if gc {
                if on {
                    0x3e90
                } else {
                    0x3e00
                }
            } else {
                0x010000 | u32::from(on)
            },
        )?;
    }
    Ok(())
}
pub(crate) fn control(file: *mut b::file, slot: u32, scenario: u32) -> i32 {
    super::power::with_session(slot, file, |sensor, bus, state| {
        set_mode(sensor, bus, state, slot as usize, scenario as usize)
    })
}
// Only integer types without invalid bit patterns or padding cross this boundary.
trait Wire: Copy {}
impl Wire for u32 {}
impl Wire for u64 {}
impl Wire for u16 {}
impl<const N: usize> Wire for [u16; N] {}
impl Wire for [u32; 115] {}
impl<const N: usize> Wire for [u64; N] {}
fn user_read<T: Wire>(ptr: u64) -> Result<T, i32> {
    let mut value = core::mem::MaybeUninit::<T>::uninit();
    if !unsafe {
        super::api::copy_from_user(
            value.as_mut_ptr().cast(),
            ptr as usize,
            core::mem::size_of::<T>(),
        )
    } {
        return Err(-(b::EFAULT as i32));
    }
    Ok(unsafe { value.assume_init() })
}

fn user_write<T: Wire>(ptr: u64, value: &T) -> i32 {
    if unsafe {
        super::api::copy_to_user(
            ptr as usize,
            (value as *const T).cast(),
            core::mem::size_of::<T>(),
        )
    } {
        0
    } else {
        -(b::EFAULT as i32)
    }
}

const KD_CHECK_ID: u32 = 3041;
const KD_STREAM_OFF: u32 = 3103;
const KD_STREAM_ON: u32 = 3104;
const KD_OPEN: u32 = 3105;
const KD_CLOSE: u32 = 3106;
const KD_SELECT: u32 = 3107;
const KD_ALIVE: u32 = 3108;
const KD_DRIVE: u32 = 3123;

fn discovery(q: &super::api::Feature) -> i32 {
    let len = match user_read::<u32>(q.size) {
        Ok(len) => len,
        Err(rc) => return rc,
    };
    let bytes = if q.number == KD_SELECT { 48u32 } else { 4 };
    if len < bytes {
        return -(b::EMSGSIZE as i32);
    }
    if q.number == KD_DRIVE {
        return match user_read::<u32>(q.result) {
            Ok(drive) => super::power::drive(q.slot, drive),
            Err(rc) => rc,
        };
    }
    let rc = super::power::identify(q.slot);
    if rc < 0 {
        return rc;
    }
    let sensor = match super::power::sensor(q.slot) {
        Ok(s) => s,
        Err(e) => return e,
    };
    let mut info = [0u8; 48];
    info[..4].copy_from_slice(&u32::from(sensor.descriptor().0).to_le_bytes());
    for (dst, src) in info[4..36].iter_mut().zip(sensor.name().bytes()) {
        *dst = src;
    }
    if !unsafe {
        super::api::copy_to_user(q.result as usize, (&raw const info).cast(), bytes as usize)
    } {
        return -(b::EFAULT as i32);
    }
    user_write(q.size, &bytes)
}

pub(crate) fn feature(file: *mut b::file, q: &super::api::Feature) -> i32 {
    if q.slot >= 4 {
        return -(b::EINVAL as i32);
    }
    let slot = q.slot;
    // These are feature numbers inside KD_FEATURE, not ioctl command codes.
    // Open, close and alive do not require a feature data buffer.
    match q.number {
        KD_OPEN => return super::power::open(slot, file),
        KD_CLOSE => return super::power::close(slot, file),
        KD_ALIVE => return super::power::identify(slot),
        KD_SELECT | KD_CHECK_ID | KD_DRIVE => return discovery(q),
        KD_STREAM_OFF | KD_STREAM_ON => {
            return super::power::with_session(slot, file, |sensor, bus, state| {
                stream(sensor, bus, state, slot as usize, q.number == KD_STREAM_ON)
            })
        }
        _ => {}
    }
    let len = match user_read::<u32>(q.size) {
        Ok(len) => len,
        Err(rc) => return rc,
    };

    if len < hw::feature_size(q.number) {
        return -(b::EMSGSIZE as i32);
    }
    let modes = &SENSOR_MODES[slot as usize];
    let scalar = |v: u32| {
        let rc = user_write(q.result, &v);
        if rc < 0 {
            rc
        } else {
            user_write(q.size, &4u32)
        }
    };
    match q.number {
        3002 | 3003 => {
            let (scenario, lines) = match super::power::timing(slot) {
                Ok(x) => x,
                Err(rc) => return rc,
            };
            let Some(mode) = modes.get(scenario) else {
                return -(b::EINVAL as i32);
            };
            return scalar(if q.number == 3003 {
                mode.pclk
            } else if lines != 0 {
                (mode.period & 65535) | (lines << 16)
            } else {
                mode.period
            });
        }
        3063 => return scalar(25),
        3125 => return scalar(2),
        3042 => return user_read::<[u16; 2]>(q.result).map_or_else(|e| e, |_| 0),
        3004 | 3006 | 3079 | 3080 | 3093 | 3251 => {
            let value = match if q.number == 3093 {
                user_read::<u16>(q.result).map(u32::from)
            } else {
                user_read::<u32>(q.result)
            } {
                Ok(v) => v,
                Err(rc) => return rc,
            };
            if q.number == 3079 {
                return super::power::with_session(slot, ptr::null_mut(), |_, _, s| {
                    if value > 2400 {
                        return Err(HwError::Range);
                    }
                    s.fps = value;
                    Ok(())
                });
            }
            return super::power::with_session(slot, file, |sensor, bus, state| {
                let mode = modes.get(state.scenario).ok_or(HwError::Invalid)?;
                state.setting(sensor, bus, q.number, value, mode.period >> 16)
            });
        }
        _ => (),
    }
    let [value, dst] = match user_read::<[u64; 2]>(q.result) {
        Ok(pair) => pair,
        Err(rc) => return rc,
    };
    match q.number {
        3131 if slot == 0 => hw::binning(dst).map_or_else(|e| e.to_errno(), scalar),
        3058 | 3059 | 3081 | 3082 | 3086 | 3089 | 3098 | 3111 | 3124 | 3128 | 3129 | 3130
        | 3138 => {
            let scenario = value as usize;
            let Some(mode) = modes.get(scenario) else {
                return -(b::EINVAL as i32);
            };
            let v = match q.number {
                3058 => {
                    if dst > 2400 {
                        return -(b::EINVAL as i32);
                    }
                    return super::power::video_floor(slot, file, scenario, dst, mode);
                }
                3059 => mode.fps10,
                3081 => return user_write(dst, &mode.crop),
                3082 => {
                    return user_write(dst, &crate::sensor_info::SENSOR_VC[slot as usize][scenario])
                }
                3086 => {
                    if slot != 0 {
                        return -(b::EOPNOTSUPP as i32);
                    }
                    if dst == 0 {
                        return -(b::EINVAL as i32);
                    }
                    if !hw::pdaf(slot, scenario) {
                        return 0;
                    }
                    return user_write(dst, &hw::pd_info(scenario));
                }
                3089 => u32::from(hw::pdaf(slot, scenario)),
                3098 | 3138 => 0,
                3111 => mode.mipi,
                3124 => return user_write(dst, &hw::VC2),
                3128 => {
                    if slot == 1 {
                        6160000
                    } else {
                        6150000
                    }
                }
                3129 => mode.pclk,
                _ => mode.period,
            };
            user_write(q.result.wrapping_add(8), &u64::from(v))
        }
        // These discovery requests must never program shutter or frame length.
        3133 | 3134 | 3135 | 3137 => {
            const GAIN_INFO: [[u64; 7]; 4] = [
                [64, 992, 50, 1, 1, 8, 2],
                [64, 1024, 50, 1, 1, 8, 0],
                [64, 768, 50, 1, 2, 4, 1],
                [64, 1024, 50, 1, 3, 20, 2],
            ];
            let g = GAIN_INFO[slot as usize];
            let result = match q.number {
                3133 => [value, g[0], g[1]],
                3134 => [g[2], g[3], g[4]],
                3135 => [value, g[5], g[6]],
                _ => [value, 1, [24, 8, 16, 10][slot as usize]],
            };
            if len >= 24 {
                user_write(q.result, &result)
            } else if q.number == 3135 && len >= 16 {
                user_write(q.result, &[result[0], result[1]])
            } else {
                -(b::EMSGSIZE as i32)
            }
        }
        _ => -(b::EOPNOTSUPP as i32),
    }
}
