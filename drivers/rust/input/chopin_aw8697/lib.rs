// SPDX-License-Identifier: GPL-2.0-only
//! Chopin AW8697 input FF and vibration controls.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/aw8697.rs"]
pub mod aw8697;
mod ff;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;

use aw8697::{Effect, Requests, Rtp, RTP_FIRST, RTP_LAST, SLOTS, WAVES};
use core::ffi::c_char;
use ff::{ff_effect, FfDevice, FF_CONSTANT, FF_CUSTOM, FF_GAIN, FF_PERIODIC};
use hw_traits::{Delay, HwError, HwResult, I2cBus};
use kernel::{bindings as b, prelude::*};
use kmi::{
    ffi::Borrowed,
    firmware::{self, FirmwareGuard},
    gpio,
    i2c::{self, i2c_client, i2c_driver},
    input::{self, input_dev},
    platform as p, profile,
    sync::{IrqLock, Mutex, Storage},
    work::FreezableWork,
};
struct ChopinAw8697;

module! {
    type: ChopinAw8697,
    name: "chopin_aw8697",
    authors: ["Chopin"],
    description: "Chopin AW8697 LRA haptics",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-aw8697", "of:N*T*Cawinic,aw8697_haptic"],
}

const INVALID: i32 = -(b::EINVAL as i32);
static IO: Mutex = Mutex::new();
static DRIVER: Storage<i2c_driver> = Storage::zeroed();
static MATCHES: p::Matches<3> =
    p::Matches::new([c"xiaomi,chopin-aw8697", c"awinic,aw8697_haptic", c""]);

impl I2cBus for Borrowed<'_, i2c_client> {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        if addr != aw8697::ADDR {
            return Err(HwError::Invalid);
        }
        match (tx, rx) {
            ([reg], [out]) => {
                *out = self.read_byte(*reg).map_err(HwError::Errno)?;
                Ok(())
            }
            ([reg, v], []) => match self.write_byte(*reg, *v) {
                0 => Ok(()),
                rc => Err(HwError::Errno(rc)),
            },
            ([6, ..], []) if tx.len() <= 513 => {
                // One register prefix per FIFO burst. The adapter copies
                // the immutable write buffer into its own DMA storage.
                let mut msg = i2c::i2c_msg {
                    addr,
                    flags: 0,
                    len: tx.len() as u16,
                    buf: tx.as_ptr().cast_mut(),
                };
                match unsafe { i2c::i2c_transfer((*self.ptr()).adapter, &mut msg, 1) } {
                    1 => Ok(()),
                    rc if rc < 0 => Err(HwError::Errno(rc)),
                    _ => Err(HwError::Io),
                }
            }
            _ => Err(HwError::Invalid),
        }
    }
}

impl Delay for Borrowed<'_, i2c_client> {
    fn delay_us(&mut self, us: u32) {
        unsafe {
            b::usleep_range_state(
                us as _,
                us.saturating_add(150) as _,
                b::TASK_UNINTERRUPTIBLE,
            )
        }
    }
}

// Only the motor is protected by IO. Input callbacks never sleep and may
// take requests with IRQs off. Order is IO -> requests, never the reverse.
struct Device {
    client: *mut i2c_client,
    reset: *mut b::gpio_desc,
    requests: IrqLock<Requests>,
    motor: Motor,
    play: FreezableWork,
    gain: FreezableWork,
    firmware: FreezableWork,
}

#[derive(Default)]
struct Motor {
    active: bool,
    playing: u32,
    left: u32,
    retries: u8,
    starts: u32,
    stops: u32,
    faults: u32,
    done: u32,
    recoveries: u32,
    duration: u32,
    gain: u8,
    index: u8,
    vmax: u8,
    stream: Option<Rtp>,
    // One immutable waveform per FF slot, plus one for sysfs.
    images: [Option<FirmwareGuard>; SLOTS + 1],
}

unsafe fn requests<R>(d: *mut Device, f: impl FnOnce(&mut Requests) -> R) -> R {
    unsafe { IrqLock::with(&raw mut (*d).requests, f) }
}

unsafe fn reset(d: *mut Device) -> HwResult {
    unsafe {
        gpio::gpiod_set_value_cansleep((*d).reset, 1);
        b::usleep_range_state(2000, 2500, b::TASK_UNINTERRUPTIBLE);
        gpio::gpiod_set_value_cansleep((*d).reset, 0);
        b::usleep_range_state(4000, 5000, b::TASK_UNINTERRUPTIBLE);
        aw8697::identify(&mut Borrowed::new((*d).client))
    }
}

fn ticks(ms: u32) -> usize {
    kernel::time::msecs_to_jiffies(ms) as usize
}

// Only freezable work requests firmware. After the early boot retry window,
// a new user request can still trigger a load if the mount appeared late.
unsafe extern "C" fn firmware_work(w: *mut b::work_struct) {
    unsafe {
        let d = kernel::container_of!(w, Device, firmware.delayed.work);
        if requests(d, |q| q.shutting_down || q.samples[0] != 0) {
            return;
        }
        let dev = Borrowed::new(&raw mut (*(*d).client).dev);
        let image = FirmwareGuard::request(dev, firmware::HAPTIC);
        IO.with(|| {
            if requests(d, |q| q.shutting_down) {
                return;
            }
            let m = &mut (*d).motor;
            let result = image.and_then(|fw| {
                let mut bus = Borrowed::new((*d).client);
                if m.faults != 0 {
                    reset(d).map_err(|e| e.to_errno())?
                }
                aw8697::load(&mut bus, fw.as_slice()).map_err(|e| e.to_errno())
            });
            match result {
                Ok(samples) => {
                    m.retries = 0;
                    if m.faults != 0 {
                        m.recoveries = m.recoveries.saturating_add(1)
                    }
                    requests(d, |q| q.samples = samples);
                }
                Err(rc) => {
                    if m.retries == 0 || m.retries == 8 {
                        pr_warn!("AW8697 waveform load failed ({})\n", rc);
                    }
                    if m.retries < 8 {
                        let delay = 1000u32 << m.retries.min(4);
                        m.retries += 1;
                        requests(d, |q| {
                            if !q.shutting_down {
                                FreezableWork::queue(&raw mut (*d).firmware, ticks(delay))
                            }
                        });
                    }
                }
            }
        });
    }
}

// Called with the requests lock. No asynchronous producer may race a drain.
unsafe fn ready(d: *mut Device, q: &Requests) -> HwResult {
    if q.shutting_down {
        return Err(HwError::Io);
    }
    if q.samples[0] == 0 {
        unsafe { FreezableWork::queue(&raw mut (*d).firmware, 0) }
        return Err(HwError::Again);
    }
    Ok(())
}

unsafe fn device(input: *mut input_dev) -> *mut Device {
    unsafe { b::dev_get_drvdata(&raw mut (*input).dev).cast() }
}

unsafe extern "C" {
    fn ktime_get_boot_fast_ns() -> u64;
}

fn now_ms() -> u64 {
    unsafe { ktime_get_boot_fast_ns() / 1_000_000 }
}

// Firmware requests can sleep. Resolve them on upload/store outside IO,
// so a missing file fails synchronously without starving an active FIFO.
unsafe fn waveform(d: *mut Device, index: usize, slot: usize) -> HwResult<(FirmwareGuard, Effect)> {
    let spec = firmware::FirmwareSpec {
        name: aw8697::rtp_name(index)?,
        stage: firmware::FirmwareStage::VendorRoot,
    };
    let dev = unsafe { Borrowed::new(&raw mut (*(*d).client).dev) };
    let fw = FirmwareGuard::request(dev, spec).map_err(HwError::Errno)?;
    let duration = Rtp::duration(fw.as_slice().len())?;
    Ok((
        fw,
        Effect {
            rtp: Some(slot),
            duration,
            ..Effect::default()
        },
    ))
}

unsafe extern "C" fn aw_upload(input: *mut input_dev, e: *mut ff_effect, _: *mut ff_effect) -> i32 {
    unsafe {
        let d = device(input);
        if e.is_null() || !(0..SLOTS as i16).contains(&(*e).id) || (*e).replay.delay != 0 {
            return INVALID;
        }
        let slot = (*e).id as usize;
        let mut image = None;
        let config = match (*e).type_ {
            FF_CONSTANT => Effect {
                rtp: None,
                wave: WAVES as u8,
                duration: u32::from((*e).replay.length).min(15000),
                level: (*e).u.constant.level.max(0) as u16,
            },
            FF_PERIODIC => {
                let p = (*e).u.periodic;
                // Linux counts s16 samples. Xiaomi also sends the byte count.
                if p.waveform != FF_CUSTOM
                    || !matches!(p.custom_len, 3 | 6)
                    || p.custom_data.is_null()
                {
                    return INVALID;
                }
                let mut data = [0_i16; 3];
                if b::copy_from_user(data.as_mut_ptr().cast(), p.custom_data.cast(), 6) != 0 {
                    return -(b::EFAULT as i32);
                }
                let effect = if (RTP_FIRST..=RTP_LAST).contains(&data[0]) {
                    let (fw, mut effect) = match waveform(d, (data[0] - RTP_FIRST) as usize, slot) {
                        Ok(pair) => pair,
                        Err(e) => return e.to_errno(),
                    };
                    image = Some(fw);
                    effect.level = p.magnitude.max(0) as u16;
                    effect
                } else {
                    match requests(d, |q| {
                        ready(d, q)?;
                        q.click(data[0], p.magnitude)
                    }) {
                        Ok(click) => click,
                        Err(e) => return e.to_errno(),
                    }
                };
                data[1] = (effect.duration / 1000) as i16;
                data[2] = effect.duration as i16;
                if b::copy_to_user(p.custom_data.cast(), data.as_ptr().cast(), 6) != 0 {
                    return -(b::EFAULT as i32);
                }
                effect
            }
            _ => return INVALID,
        };
        IO.with(|| {
            let Some(target) = (*d).motor.images.get_mut(slot) else {
                return INVALID;
            };
            let result = requests(d, |q| {
                if q.shutting_down {
                    return Err(HwError::Io);
                }
                if q.upload(slot, config)? {
                    FreezableWork::schedule(&raw mut (*d).play, 0);
                }
                Ok(())
            });
            if let Err(e) = result {
                return e.to_errno();
            }
            *target = image;
            0
        })
    }
}

unsafe extern "C" fn aw_gain(input: *mut input_dev, level: u16) {
    unsafe {
        let d = device(input);
        requests(d, |q| {
            if q.shutting_down {
                return;
            }
            q.set_gain(level);
            FreezableWork::schedule(&raw mut (*d).gain, 0);
        });
    }
}

unsafe extern "C" fn gain_work(w: *mut b::work_struct) {
    unsafe {
        let d = kernel::container_of!(w, Device, gain.delayed.work);
        IO.with(|| {
            let gain = requests(d, |q| if q.shutting_down { None } else { q.take_gain() });
            if let Some(v) = gain {
                if (*d).motor.active {
                    let mut bus = Borrowed::new((*d).client);
                    if let Err(e) = aw8697::gain(&mut bus, v) {
                        pr_warn!("AW8697 gain failed ({})\n", e.to_errno());
                    }
                }
            }
        });
    }
}

unsafe extern "C" fn aw_play(input: *mut input_dev, id: i32, value: i32) -> i32 {
    unsafe {
        let d = device(input);
        requests(d, |q| {
            match ready(d, q).and_then(|()| q.play(id, value)) {
                Ok(true) => FreezableWork::schedule(&raw mut (*d).play, 0),
                Ok(false) => (),
                Err(e) => return e.to_errno(),
            }
            0
        })
    }
}

unsafe fn schedule_play(d: *mut Device, seq: u32, ms: u32) {
    unsafe {
        requests(d, |q| {
            if !q.shutting_down && q.sequence == seq {
                FreezableWork::schedule(&raw mut (*d).play, ticks(ms));
            }
        });
    }
}

unsafe extern "C" fn play_work(w: *mut b::work_struct) {
    unsafe {
        let d = kernel::container_of!(w, Device, play.delayed.work);
        IO.with(|| {
            let Some((mut effect, seq, samples)) = requests(d, |q| {
                (!q.shutting_down && q.samples[0] != 0).then_some((q.next, q.sequence, q.samples))
            }) else {
                return;
            };
            let m = &mut (*d).motor;
            let mut bus = Borrowed::new((*d).client);
            let result: HwResult = (|| {
                if m.playing == seq {
                    if let Some(stream) = &mut m.stream {
                        let slot = effect.rtp.ok_or(HwError::Invalid)?;
                        let fw = m
                            .images
                            .get(slot)
                            .and_then(Option::as_ref)
                            .ok_or(HwError::Invalid)?;
                        if !stream.poll(&mut bus, fw.as_slice(), now_ms())? {
                            schedule_play(d, seq, 8);
                            return Ok(());
                        }
                    }
                }
                m.stream = None;
                if m.active {
                    let done = aw8697::stop(&mut bus)?;
                    m.done = m.done.saturating_add(u32::from(done));
                    m.stops = m.stops.saturating_add(1);
                    m.active = false;
                }
                if m.playing != seq {
                    m.left = effect.duration;
                    m.playing = seq;
                }
                if m.left == 0 {
                    return Ok(());
                }
                aw8697::set_vmax(&mut bus, m.vmax)?;
                let slice = if let Some(slot) = effect.rtp {
                    let fw = m
                        .images
                        .get(slot)
                        .and_then(Option::as_ref)
                        .ok_or(HwError::Invalid)?;
                    m.stream = Some(Rtp::start(&mut bus, fw.as_slice(), effect.level, now_ms())?);
                    m.left = 0;
                    // No interrupt pin in the Chopin DT. Poll well inside
                    // the 64 ms of audio buffered at almost-full.
                    8
                } else {
                    effect.duration = m.left;
                    let slice = aw8697::launch(&mut bus, effect, &samples)?;
                    m.left = m.left.saturating_sub(slice);
                    slice
                };
                m.starts = m.starts.saturating_add(1);
                m.active = true;
                // Schedule even the final stop. A newer request already moved
                // this work to zero delay and must not be postponed.
                schedule_play(d, seq, slice);
                Ok(())
            })();
            if let Err(e) = result {
                m.active = false;
                m.stream = None;
                m.left = 0;
                m.faults = m.faults.saturating_add(1);
                gpio::gpiod_set_value_cansleep((*d).reset, 1);
                requests(d, |q| {
                    q.samples = [0; WAVES];
                    if !q.shutting_down {
                        FreezableWork::schedule(&raw mut (*d).firmware, 0)
                    }
                });
                pr_warn!("AW8697 motor fault ({})\n", e.to_errno());
            }
        });
    }
}

static ATTRS: Storage<[b::device_attribute; 9]> = Storage::zeroed();
static PTRS: Storage<[*mut b::attribute; 10]> = Storage::zeroed();
static GROUP: Storage<b::attribute_group> = Storage::zeroed();

unsafe fn attr_index(attr: *mut b::device_attribute) -> usize {
    // All callbacks belong to this single static attribute array.
    unsafe { attr.offset_from_unsigned(ATTRS.ptr().cast()) }
}

unsafe extern "C" fn show(
    dev: *mut b::device,
    attr: *mut b::device_attribute,
    out: *mut c_char,
) -> isize {
    unsafe {
        let d = b::dev_get_drvdata(dev).cast::<Device>();
        IO.with(|| {
            let m = &(*d).motor;
            let value = match attr_index(attr) {
                0 => u32::from(m.active),
                1 => m.duration,
                2 => return b::sysfs_emit(out, c"0x%02x\n".as_ptr(), u32::from(m.gain)) as isize,
                3 => u32::from(m.index),
                4 => 1767,
                5 => return b::sysfs_emit(out, c"0x%02x\n".as_ptr(), u32::from(m.vmax)) as isize,
                6 => {
                    return b::sysfs_emit(
                        out,
                        c"rtp play: %u\n".as_ptr(),
                        m.stream.as_ref().map_or(0, |s| s.sent as u32),
                    ) as isize
                }
                _ => return INVALID as isize,
            };
            b::sysfs_emit(out, c"%u\n".as_ptr(), value) as isize
        })
    }
}

unsafe extern "C" fn store(
    dev: *mut b::device,
    attr: *mut b::device_attribute,
    buf: *const c_char,
    count: usize,
) -> isize {
    unsafe {
        let mut v = 0u32;
        if b::kstrtouint(buf, 0, &mut v) != 0 {
            return INVALID as isize;
        }
        let d = b::dev_get_drvdata(dev).cast::<Device>();
        let rtp = if attr_index(attr) == 6 && v != 0 {
            match waveform(d, v as usize, SLOTS) {
                Ok(pair) => Some(pair),
                Err(e) => return e.to_errno() as isize,
            }
        } else {
            None
        };
        IO.with(|| {
            let m = &mut (*d).motor;
            match attr_index(attr) {
                0 | 6 => {
                    let (image, mut e) = match rtp {
                        Some((fw, e)) => (Some(fw), e),
                        None => (
                            None,
                            Effect {
                                rtp: None,
                                wave: m.index,
                                duration: if v == 0 {
                                    0
                                } else if m.duration == 0 {
                                    20
                                } else {
                                    m.duration
                                },
                                level: 0,
                            },
                        ),
                    };
                    e.level = (u32::from(m.gain) * 32767 / 128) as u16;
                    let result: HwResult = requests(d, |q| {
                        ready(d, q)?;
                        q.submit(-1, e)?;
                        FreezableWork::schedule(&raw mut (*d).play, 0);
                        Ok(())
                    });
                    if let Err(e) = result {
                        return e.to_errno() as isize;
                    }
                    m.images[SLOTS] = image;
                }
                5 => {
                    if requests(d, |q| q.shutting_down) {
                        return -(b::ENODEV as isize);
                    }
                    let code = aw8697::vmax(v);
                    if m.active {
                        if let Err(e) = aw8697::set_vmax(&mut Borrowed::new((*d).client), code) {
                            return e.to_errno() as isize;
                        }
                    }
                    m.vmax = code;
                }
                1 => m.duration = v.min(15000),
                2 => m.gain = v.clamp(1, 128) as u8,
                3 if (1..=WAVES as u32).contains(&v) => m.index = v as u8,
                _ => return INVALID as isize,
            }
            count as isize
        })
    }
}

profile::select_profile! {
    lab {
        unsafe extern "C" fn debug_show(
            dev: *mut b::device,
            attr: *mut b::device_attribute,
            out: *mut c_char,
        ) -> isize {
            unsafe {
                let d = b::dev_get_drvdata(dev).cast::<Device>();
                IO.with(|| {
                    let m = &(*d).motor;
                    if attr_index(attr) == 7 {
                        return b::sysfs_emit(
                            out,
                            c"starts=%u done=%u stops=%u idle=%u faults=%u recoveries=%u\n".as_ptr(),
                            m.starts,
                            m.done,
                            m.stops,
                            u32::from(!m.active),
                            m.faults,
                            m.recoveries,
                        ) as isize;
                    }
                    if requests(d, |q| q.shutting_down) {
                        return -(b::ENODEV as isize);
                    }
                    let mut bus = Borrowed::new((*d).client);
                    let mut written = 0i32;
                    for reg in aw8697::REGISTERS {
                        let v = match aw8697::read(&mut bus, reg) {
                            Ok(v) => v,
                            Err(e) => return e.to_errno() as isize,
                        };
                        written = written.saturating_add(b::sysfs_emit_at(
                            out,
                            written,
                            c"reg:0x%02x=0x%02x\n".as_ptr(),
                            u32::from(reg),
                            u32::from(v),
                        ));
                    }
                    written as isize
                })
            }
        }
        unsafe fn debug_attrs() {
            unsafe {
                add_attr(7, c"effects", debug_show);
                add_attr(8, c"reg", debug_show);
            }
        }
    }
    release {
        unsafe fn debug_attrs() {}
    }
}

unsafe fn add_attr(i: usize, name: &'static core::ffi::CStr, read: kmi::sysfs::Show) {
    unsafe {
        let entry = ATTRS.ptr().cast::<b::device_attribute>().add(i);
        (*entry).attr.name = name.as_ptr();
        (*entry).attr.mode = if matches!(i, 0..=3 | 5 | 6) {
            0o644
        } else {
            0o444
        };
        (*entry).show = Some(read);
        if matches!(i, 0..=3 | 5 | 6) {
            (*entry).store = Some(store)
        }
        PTRS.ptr()
            .cast::<*mut b::attribute>()
            .add(i)
            .write(&raw mut (*entry).attr);
    }
}

unsafe fn init_attrs() {
    unsafe {
        for (i, name) in [
            c"activate",
            c"duration",
            c"gain",
            c"index",
            c"f0_value",
            c"vmax",
            c"rtp",
        ]
        .into_iter()
        .enumerate()
        {
            add_attr(i, name, show);
        }
        debug_attrs();
        (*GROUP.ptr()).attrs = PTRS.ptr().cast();
    }
}

unsafe extern "C" fn probe(client: *mut i2c_client) -> i32 {
    // SAFETY: devres allocates Device before input so callbacks always have
    // live storage. No work can be queued until input is published.
    unsafe {
        if (*client).addr != aw8697::ADDR {
            return INVALID;
        }
        let dev = &raw mut (*client).dev;
        let reset_pin = match kernel::error::from_err_ptr(gpio::devm_gpiod_get(
            dev,
            c"reset".as_ptr(),
            gpio::GPIOD_OUT_HIGH,
        )) {
            Ok(pin) => pin,
            Err(e) => return e.to_errno(),
        };
        let state =
            p::devm_kzalloc(dev, core::mem::size_of::<Device>(), b::GFP_KERNEL).cast::<Device>();
        if state.is_null() {
            return -(b::ENOMEM as i32);
        }
        (*state).client = client;
        (*state).reset = reset_pin;
        (&raw mut (*state).motor).write(Motor {
            vmax: aw8697::MAX_VMAX,
            duration: 20,
            gain: 128,
            index: WAVES as u8,
            ..Motor::default()
        });
        (*state).requests = IrqLock::new(Requests::default());
        FreezableWork::init(&raw mut (*state).play, play_work);
        FreezableWork::init(&raw mut (*state).gain, gain_work);
        FreezableWork::init(&raw mut (*state).firmware, firmware_work);
        if let Err(e) = reset(state) {
            return e.to_errno();
        }
        i2c::i2c_set_clientdata(client, state.cast());
        let input = input::devm_input_allocate_device(dev);
        if input.is_null() {
            return -(b::ENOMEM as i32);
        }
        (*input).name = c"aw8697_haptic".as_ptr();
        (*input).id.bustype = ff::BUS_I2C;
        (*input).id.product = 0x8697;
        b::dev_set_drvdata(&raw mut (*input).dev, state.cast());
        input::input_set_capability(input, ff::EV_FF, FF_CONSTANT as u32);
        input::input_set_capability(input, ff::EV_FF, FF_GAIN);
        input::input_set_capability(input, ff::EV_FF, FF_PERIODIC as u32);
        input::input_set_capability(input, ff::EV_FF, FF_CUSTOM as u32);
        let ret = ff::input_ff_create(input, SLOTS as u32);
        if ret != 0 {
            return ret;
        }
        let ffdev = (*input).ff.cast::<FfDevice>();
        if ffdev.is_null() {
            return -(b::EIO as i32);
        }
        (*ffdev).upload = Some(aw_upload);
        (*ffdev).playback = Some(aw_play);
        (*ffdev).set_gain = Some(aw_gain);

        let ret = input::input_register_device(input);
        if ret != 0 {
            return ret;
        }

        let rc = b::devm_device_add_group(dev, GROUP.ptr());
        if rc != 0 {
            shutdown(client);
            return rc;
        }
        FreezableWork::queue(&raw mut (*state).firmware, 0);
        0
    }
}

unsafe fn quiesce(d: *mut Device, removing: bool) {
    unsafe {
        let client = (*d).client;
        requests(d, Requests::quiesce);
        FreezableWork::drain(&raw mut (*d).firmware);
        FreezableWork::drain(&raw mut (*d).play);
        FreezableWork::drain(&raw mut (*d).gain);
        IO.with(|| {
            if (*d).motor.active {
                let _ = aw8697::stop(&mut Borrowed::new(client));
                (*d).motor.active = false;
            }
            (*d).motor.stream = None;
            (*d).motor.left = 0;
            if removing {
                (*d).motor.images = Default::default();
            }
            requests(d, |q| q.samples = [0; WAVES]);
            gpio::gpiod_set_value_cansleep((*d).reset, 1);
        });
    }
}

unsafe extern "C" fn shutdown(client: *mut i2c_client) {
    unsafe { quiesce(i2c::i2c_get_clientdata(client).cast(), true) }
}
unsafe extern "C" fn suspend(dev: *mut b::device) -> i32 {
    unsafe { quiesce(b::dev_get_drvdata(dev).cast(), false) }
    0
}
unsafe extern "C" fn resume(dev: *mut b::device) -> i32 {
    unsafe {
        let d = b::dev_get_drvdata(dev).cast::<Device>();
        IO.with(|| {
            if let Err(e) = reset(d) {
                return e.to_errno();
            }
            requests(d, |q| {
                q.shutting_down = false;
                FreezableWork::queue(&raw mut (*d).firmware, 0);
            });
            0
        })
    }
}
static PM: b::dev_pm_ops = b::dev_pm_ops {
    suspend: Some(suspend),
    resume: Some(resume),
    freeze: Some(suspend),
    thaw: Some(resume),
    poweroff: Some(suspend),
    restore: Some(resume),
    ..unsafe { core::mem::zeroed() }
};

impl kernel::Module for ChopinAw8697 {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            init_attrs();
            IO.init(c"chopin_aw8697");
            let driver = DRIVER.ptr();
            (*driver).probe = Some(probe);
            (*driver).driver.pm = &PM;
            (*driver).remove = Some(shutdown);
            (*driver).shutdown = Some(shutdown);
            (*driver).driver.name = c"chopin-aw8697".as_ptr();
            (*driver).driver.of_match_table = MATCHES.as_ptr();
            kernel::error::to_result(i2c::i2c_register_driver(owner.as_ptr(), driver))?;
        }
        Ok(Self)
    }
}

impl Drop for ChopinAw8697 {
    fn drop(&mut self) {
        unsafe {
            i2c::i2c_del_driver(DRIVER.ptr());
        }
    }
}
