// SPDX-License-Identifier: GPL-2.0-only
//! AW8697 RAM image, stock tuning and force-feedback playback.
#![forbid(unsafe_code)]

use crate::hw_traits::{Delay, HwError, HwResult, I2cBus};

/// Fixed Chopin motor address.
pub const ADDR: u16 = 0x5a;
const ID: u8 = 0x00;
const CTRL: u8 = 0x04;
const GO: u8 = 0x05;
const SEQ1: u8 = 0x07;
const SEQ2: u8 = 0x08;
const LOOP: u8 = 0x0f;
const DBGCTRL: u8 = 0x20;
const BASE: u8 = 0x21;
const DATCTRL: u8 = 0x2b;
const PWMPRC: u8 = 0x2d;
const PWM: u8 = 0x2e;
const LDOCTRL: u8 = 0x2f;
const BSTDBG1: u8 = 0x31;
const BSTDBG2: u8 = 0x32;
const BSTDBG3: u8 = 0x33;
const BSTCFG: u8 = 0x34;
const ANADBG: u8 = 0x35;
const ANACTRL: u8 = 0x36;
const CPDBG: u8 = 0x37;
const GAIN: u8 = 0x39;
const BST_VOL: u8 = 0x3a;
const BSTDBG6: u8 = 0x3c;
const PRLVL: u8 = 0x3e;
const PRTIME: u8 = 0x3f;
const RAM_ADDR: u8 = 0x40;
const RAM_DATA: u8 = 0x42;
const STATE: u8 = 0x46;
const BST_AUTO: u8 = 0x47;
const CONT_CTRL: u8 = 0x48;
const F_PRE_H: u8 = 0x49;
const F_PRE_L: u8 = 0x4a;
const TSET: u8 = 0x4d;
const TRIM_LRA: u8 = 0x5b;
const R_SPARE: u8 = 0x5d;
const SW_BRAKE: u8 = 0x5e;
const DETCTRL: u8 = 0x5f;

const STANDBY: u8 = 0x43;
const INT: u8 = 2;
const HARD_FAULTS: u8 = 6;
/// Ten click waveforms followed by the sustain loop.
pub const WAVES: usize = 11;
/// Linux FF effect slots.
pub const SLOTS: usize = 16;
/// Diagnostic registers, in stock display order.
pub const REGISTERS: [u8; 15] = [
    ID, 1, INT, CTRL, GO, SEQ1, PWM, BSTCFG, GAIN, BST_VOL, STATE, BST_AUTO, TRIM_LRA, SW_BRAKE,
    DETCTRL,
];

/// Read one AW8697 register.
pub fn read(bus: &mut impl I2cBus, reg: u8) -> HwResult<u8> {
    let mut v = [0];
    bus.write_read(ADDR, &[reg], &mut v)?;
    Ok(v[0])
}
fn write(bus: &mut impl I2cBus, reg: u8, val: u8) -> HwResult {
    bus.write(ADDR, &[reg, val])
}
fn address(bus: &mut impl I2cBus, reg: u8, addr: u16) -> HwResult {
    let [hi, lo] = addr.to_be_bytes();
    write(bus, reg, hi)?;
    write(bus, reg + 1, lo)
}
/// Reject other Awinic chip revisions.
pub fn identify(bus: &mut impl I2cBus) -> HwResult {
    if read(bus, ID)? == 0x97 {
        Ok(())
    } else {
        Err(HwError::NoDev)
    }
}

const TUNING: [(u8, u8); 25] = [
    (DBGCTRL, 0xa4),
    (DATCTRL, 0xe0),
    (PWMPRC, 0x20),
    (PWM, 0xc1),
    (LDOCTRL, 0x20),
    (BSTDBG1, 0x30),
    (BSTDBG2, 0xeb),
    (BSTDBG3, 0xd4),
    (BSTCFG, 0x05),
    (ANADBG, 0x1e),
    (ANACTRL, 0x29),
    (CPDBG, 0x18),
    (BST_VOL, 0x5e),
    (BSTDBG6, 0x04),
    (PRLVL, 0x3f),
    (PRTIME, 0x12),
    (BST_AUTO, 0x01),
    (CONT_CTRL, 0x99),
    (F_PRE_H, 0x08),
    (F_PRE_L, 0xd6),
    (TSET, 0x1a),
    (TRIM_LRA, 0x0f),
    (R_SPARE, 0x68),
    (SW_BRAKE, 0x2c),
    (DETCTRL, 0x20),
];
const BASE_ADDR: u16 = 0x800;
/// Exact length of aw8697_haptic.bin.
pub const IMAGE_SIZE: usize = 3622;
const END: u16 = BASE_ADDR + IMAGE_SIZE as u16 - 4;

/// Check checksum, base and every inclusive waveform interval before any I/O.
pub fn parse(data: &[u8]) -> HwResult<[u16; WAVES]> {
    if data.len() != IMAGE_SIZE {
        return Err(HwError::Invalid);
    }
    let sum = data[2..]
        .iter()
        .fold(0u16, |a, b| a.wrapping_add(u16::from(*b)));
    if sum != 0xe010 || data[..2] != sum.to_be_bytes() || data[2..4] != BASE_ADDR.to_be_bytes() {
        return Err(HwError::Invalid);
    }
    let mut samples = [0; WAVES];
    let mut next = BASE_ADDR + WAVES as u16 * 4 + 1;
    for (n, entry) in samples.iter_mut().zip(data[5..].as_chunks::<4>().0) {
        let begin = u16::from_be_bytes([entry[0], entry[1]]);
        let end = u16::from_be_bytes([entry[2], entry[3]]);
        if begin != next || end < begin || end >= END {
            return Err(HwError::Invalid);
        }
        next = end + 1;
        *n = next - begin;
    }
    if next != END {
        return Err(HwError::Invalid);
    }
    Ok(samples)
}

/// Write RAM, verify each byte and leave the part in boosted standby.
pub fn load(bus: &mut impl I2cBus, data: &[u8]) -> HwResult<[u16; WAVES]> {
    let samples = parse(data)?;
    write(bus, CTRL, 0x21)?;
    let verify = (|| {
        address(bus, BASE, BASE_ADDR)?;
        address(bus, RAM_ADDR, BASE_ADDR)?;
        for &v in &data[4..] {
            write(bus, RAM_DATA, v)?
        }
        address(bus, RAM_ADDR, BASE_ADDR)?;
        for &v in &data[4..] {
            if read(bus, RAM_DATA)? != v {
                return Err(HwError::Io);
            }
        }
        Ok(())
    })();
    let standby = write(bus, CTRL, STANDBY);
    verify?;
    standby?;
    for (reg, val) in TUNING {
        write(bus, reg, val)?
    }
    Ok(samples)
}

/// Chopin uses boost code 15 for both RAM and RTP. Never exceed the
/// board setting, even if the part accepts a larger five-bit code.
pub const MAX_VMAX: u8 = 0x0f;

/// Clamp a raw sysfs boost code before narrowing it.
pub fn vmax(value: u32) -> u8 {
    value.min(u32::from(MAX_VMAX)) as u8
}

/// Program the board-limited boost setting.
pub fn set_vmax(bus: &mut impl I2cBus, value: u8) -> HwResult {
    // Preserve the non-voltage bits of the board's BSTDBG4 tuning.
    write(bus, BST_VOL, 0x40 | (value.min(MAX_VMAX) << 1))
}

/// First FF custom ID backed by RTP.
pub const RTP_FIRST: i16 = 10;
/// Last Chopin FF custom ID.
pub const RTP_LAST: i16 = 0xc5;
/// Stock aw8697_rtp_name, indexed by sysfs file number. FF IDs start
/// at 10. The final custom slot uses an optional raw vendor image.
pub fn rtp_name(index: usize) -> HwResult<&'static core::ffi::CStr> {
    static NAMES: [&core::ffi::CStr; (RTP_LAST - RTP_FIRST + 1) as usize] = [
        c"aw8697_rtp_1.bin",
        c"aw8697_rtp_1.bin",
        c"aw8697_rtp_1.bin",
        c"aw8697_rtp_1.bin",
        c"aw8697_rtp_1.bin",
        c"aw8697_rtp_1.bin",
        c"aw8697_rtp_1.bin",
        c"aw8697_rtp_1.bin",
        c"aw8697_rtp_1.bin",
        c"aw8697_rtp_1.bin",
        c"aw8697_rtp_1.bin",
        c"AcousticGuitar_RTP.bin",
        c"Blues_RTP.bin",
        c"Candy_RTP.bin",
        c"Carousel_RTP.bin",
        c"Celesta_RTP.bin",
        c"Childhood_RTP.bin",
        c"Country_RTP.bin",
        c"Cowboy_RTP.bin",
        c"Echo_RTP.bin",
        c"Fairyland_RTP.bin",
        c"Fantasy_RTP.bin",
        c"Field_Trip_RTP.bin",
        c"Glee_RTP.bin",
        c"Glockenspiel_RTP.bin",
        c"Ice_Latte_RTP.bin",
        c"Kung_Fu_RTP.bin",
        c"Leisure_RTP.bin",
        c"Lollipop_RTP.bin",
        c"MiMix2_RTP.bin",
        c"Mi_RTP.bin",
        c"MiHouse_RTP.bin",
        c"MiJazz_RTP.bin",
        c"MiRemix_RTP.bin",
        c"Mountain_Spring_RTP.bin",
        c"Orange_RTP.bin",
        c"WindChime_RTP.bin",
        c"Space_Age_RTP.bin",
        c"ToyRobot_RTP.bin",
        c"Vigor_RTP.bin",
        c"Bottle_RTP.bin",
        c"Bubble_RTP.bin",
        c"Bullfrog_RTP.bin",
        c"Burst_RTP.bin",
        c"Chirp_RTP.bin",
        c"Clank_RTP.bin",
        c"Crystal_RTP.bin",
        c"FadeIn_RTP.bin",
        c"FadeOut_RTP.bin",
        c"Flute_RTP.bin",
        c"Fresh_RTP.bin",
        c"Frog_RTP.bin",
        c"Guitar_RTP.bin",
        c"Harp_RTP.bin",
        c"IncomingMessage_RTP.bin",
        c"MessageSent_RTP.bin",
        c"Moment_RTP.bin",
        c"NotificationXylophone_RTP.bin",
        c"Potion_RTP.bin",
        c"Radar_RTP.bin",
        c"Spring_RTP.bin",
        c"Swoosh_RTP.bin",
        c"Gesture_UpSlide_RTP.bin",
        c"FOD_Motion_Planet_RTP.bin",
        c"Charge_Wire_RTP.bin",
        c"Charge_Wireless_RTP.bin",
        c"Unlock_Failed_RTP.bin",
        c"FOD_Motion1_RTP.bin",
        c"FOD_Motion2_RTP.bin",
        c"FOD_Motion3_RTP.bin",
        c"FOD_Motion4_RTP.bin",
        c"FOD_Motion_Aurora_RTP.bin",
        c"FaceID_Wrong2_RTP.bin",
        c"uninstall_animation_rtp.bin",
        c"uninstall_dialog_rtp.bin",
        c"screenshot_rtp.bin",
        c"lockscreen_camera_entry_rtp.bin",
        c"launcher_edit_rtp.bin",
        c"launcher_icon_selection_rtp.bin",
        c"taskcard_remove_rtp.bin",
        c"task_cleanall_rtp.bin",
        c"new_iconfolder_rtp.bin",
        c"notification_remove_rtp.bin",
        c"notification_cleanall_rtp.bin",
        c"notification_setting_rtp.bin",
        c"game_turbo_rtp.bin",
        c"NFC_card_rtp.bin",
        c"wakeup_voice_assistant_rtp.bin",
        c"NFC_card_slow_rtp.bin",
        c"POCO_RTP.bin",
        c"aw8697_rtp_1.bin",
        c"offline_countdown_RTP.bin",
        c"scene_bomb_injury_RTP.bin",
        c"scene_bomb_RTP.bin",
        c"door_open_RTP.bin",
        c"aw8697_rtp_1.bin",
        c"scene_step_RTP.bin",
        c"crawl_RTP.bin",
        c"scope_on_RTP.bin",
        c"scope_off_RTP.bin",
        c"magazine_quick_RTP.bin",
        c"grenade_RTP.bin",
        c"scene_getshot_RTP.bin",
        c"grenade_explosion_RTP.bin",
        c"punch_RTP.bin",
        c"pan_RTP.bin",
        c"bandage_RTP.bin",
        c"aw8697_rtp_1.bin",
        c"scene_jump_RTP.bin",
        c"vehicle_plane_RTP.bin",
        c"scene_openparachute_RTP.bin",
        c"scene_closeparachute_RTP.bin",
        c"vehicle_collision_RTP.bin",
        c"vehicle_buggy_RTP.bin",
        c"vehicle_dacia_RTP.bin",
        c"vehicle_moto_RTP.bin",
        c"firearms_akm_RTP.bin",
        c"firearms_m16a4_RTP.bin",
        c"aw8697_rtp_1.bin",
        c"firearms_awm_RTP.bin",
        c"firearms_mini14_RTP.bin",
        c"firearms_vss_RTP.bin",
        c"firearms_qbz_RTP.bin",
        c"firearms_ump9_RTP.bin",
        c"firearms_dp28_RTP.bin",
        c"firearms_s1897_RTP.bin",
        c"aw8697_rtp_1.bin",
        c"firearms_p18c_RTP.bin",
        c"aw8697_rtp_1.bin",
        c"aw8697_rtp_1.bin",
        c"CFM_KillOne_RTP.bin",
        c"CFM_Headshot_RTP.bin",
        c"CFM_MultiKill_RTP.bin",
        c"CFM_KillOne_Strong_RTP.bin",
        c"CFM_Headshot_Strong_RTP.bin",
        c"CFM_MultiKill_Strong_RTP.bin",
        c"CFM_Weapon_Grenade_Explode_RTP.bin",
        c"CFM_Weapon_Grenade_KillOne_RTP.bin",
        c"CFM_ImpactFlesh_Normal_RTP.bin",
        c"CFM_Weapon_C4_Installed_RTP.bin",
        c"CFM_Hero_Appear_RTP.bin",
        c"CFM_UI_Reward_OpenBox_RTP.bin",
        c"CFM_UI_Reward_Task_RTP.bin",
        c"CFM_Weapon_BLT_Shoot_RTP.bin",
        c"Atlantis_RTP.bin",
        c"DigitalUniverse_RTP.bin",
        c"Reveries_RTP.bin",
        c"FOD_Motion_Triang_RTP.bin",
        c"FOD_Motion_Flare_RTP.bin",
        c"FOD_Motion_Ripple_RTP.bin",
        c"FOD_Motion_Spiral_RTP.bin",
        c"gamebox_launch_rtp.bin",
        c"Gesture_Back_Pull_RTP.bin",
        c"Gesture_Back_Release_RTP.bin",
        c"alert_rtp.bin",
        c"feedback_negative_light_rtp.bin",
        c"feedback_neutral_rtp.bin",
        c"feedback_positive_rtp.bin",
        c"fingerprint_record_rtp.bin",
        c"lockdown_rtp.bin",
        c"sliding_damping_rtp.bin",
        c"todo_alldone_rtp.bin",
        c"uninstall_animation_icon_rtp.bin",
        c"signal_button_highlight_rtp.bin",
        c"signal_button_negative_rtp.bin",
        c"signal_button_rtp.bin",
        c"signal_clock_high_rtp.bin",
        c"signal_clock_rtp.bin",
        c"signal_clock_unit_rtp.bin",
        c"signal_inputbox_rtp.bin",
        c"signal_key_high_rtp.bin",
        c"signal_key_unit_rtp.bin",
        c"signal_list_highlight_rtp.bin",
        c"signal_list_rtp.bin",
        c"signal_picker_rtp.bin",
        c"signal_popup_rtp.bin",
        c"signal_seekbar_rtp.bin",
        c"signal_switch_rtp.bin",
        c"signal_tab_rtp.bin",
        c"signal_text_rtp.bin",
        c"signal_transition_light_rtp.bin",
        c"signal_transition_rtp.bin",
        c"haptics_video_rtp.bin",
        c"keyboard_clicky_down_rtp.bin",
        c"keyboard_clicky_up_rtp.bin",
        c"keyboard_linear_down_rtp.bin",
        c"keyboard_linear_up_rtp.bin",
        c"aw8697_rtp.bin",
    ];
    NAMES.get(index).copied().ok_or(HwError::Invalid)
}

const BURST: usize = BASE_ADDR as usize / 4;
const FIFO_AF: u8 = 1 << 3;
const RTP_DATA: u8 = 6;

/// A single finite, 24 kHz, one-byte-per-sample waveform.
pub struct Rtp {
    /// Number of samples accepted by the FIFO.
    pub sent: usize,
    deadline: u64,
    size: usize,
}

impl Rtp {
    /// Validate a raw image and return its duration in milliseconds.
    pub fn duration(size: usize) -> HwResult<u32> {
        if !(1..=30_000 * 24).contains(&size) {
            return Err(HwError::Invalid);
        }
        Ok((size as u32).div_ceil(24))
    }

    /// Configure the thresholds and prime the FIFO after GO.
    pub fn start(bus: &mut impl I2cBus, data: &[u8], level: u16, now: u64) -> HwResult<Self> {
        let duration = Self::duration(data.len())?;
        let mut stream = Self {
            sent: 0,
            size: data.len(),
            deadline: now.saturating_add(u64::from(duration) + 150),
        };
        address(bus, 0x23, BASE_ADDR / 4)?;
        address(bus, 0x25, BASE_ADDR - BASE_ADDR / 4)?;
        gain(bus, hw_gain(level))?;
        read(bus, INT)?; // clear a previous DONE before GO
        write(bus, CTRL, 0x46)?;
        write(bus, GO, 1)?;
        stream.fill(bus, data)?;
        Ok(stream)
    }

    fn fill(&mut self, bus: &mut impl I2cBus, data: &[u8]) -> HwResult {
        // AF is at 3/4 capacity, so one quarter is safe whenever AF
        // is clear. Bound each visit even if the status bit sticks low.
        let mut frame = [0u8; BURST + 1];
        frame[0] = RTP_DATA;
        for _ in 0..4 {
            if self.sent == self.size || read(bus, 1)? & FIFO_AF != 0 {
                break;
            }
            let end = self.sent.saturating_add(BURST).min(self.size);
            let chunk = data.get(self.sent..end).ok_or(HwError::Invalid)?;
            let packet = frame.get_mut(..=chunk.len()).ok_or(HwError::Invalid)?;
            let payload = packet.get_mut(1..).ok_or(HwError::Invalid)?;
            if payload.len() != chunk.len() {
                return Err(HwError::Invalid);
            }
            payload.copy_from_slice(chunk);
            bus.write(ADDR, packet)?;
            self.sent = end;
        }
        Ok(())
    }

    /// Return true only after the final sample drains. DONE or standby
    /// with bytes left indicates underrun, never restart the stale tail.
    pub fn poll(&mut self, bus: &mut impl I2cBus, data: &[u8], now: u64) -> HwResult<bool> {
        let status = read(bus, INT)?;
        if status & 0xe6 != 0 || data.len() != self.size {
            return Err(HwError::Io);
        }
        if status & 1 != 0 || read(bus, STATE)? & 15 == 0 {
            return if self.sent == self.size {
                Ok(true)
            } else {
                Err(HwError::Io)
            };
        }
        if now >= self.deadline {
            return Err(HwError::Timeout);
        }
        self.fill(bus, data)?;
        Ok(false)
    }
}

/// Requested vibration in stock FF units.
#[derive(Default, Copy, Clone, Debug, Eq, PartialEq)]
pub struct Effect {
    /// Firmware slot, or None for RAM.
    pub rtp: Option<usize>,
    /// One-based RAM waveform.
    pub wave: u8,
    /// Milliseconds remaining.
    pub duration: u32,
    /// FF amplitude, 0..=32767.
    pub level: u16,
}

/// Callback state accessed only under the IRQ lock.
pub struct Requests {
    /// Verified sample counts. Zero means RAM isn't ready.
    pub samples: [u16; WAVES],
    slots: [Effect; SLOTS],
    current: i32,
    gain: u16,
    gain_pending: bool,
    /// Latest request, including live amplitude.
    pub next: Effect,
    /// Invalidate delayed continuations after a new play or stop.
    pub sequence: u32,
    /// Prevent all further scheduling while draining callbacks.
    pub shutting_down: bool,
}

impl Default for Requests {
    fn default() -> Self {
        Self {
            samples: [0; WAVES],
            slots: [Effect::default(); SLOTS],
            current: -1,
            gain: 32767,
            gain_pending: false,
            next: Effect::default(),
            sequence: 0,
            shutting_down: false,
        }
    }
}
impl Requests {
    /// Translate a zero-based custom click into its 24 kHz duration.
    pub fn click(&self, index: i16, magnitude: i16) -> HwResult<Effect> {
        if !(0..WAVES as i16 - 1).contains(&index) {
            return Err(HwError::Invalid);
        }
        let samples = self.samples[index as usize];
        if samples == 0 {
            return Err(HwError::Again);
        }
        Ok(Effect {
            rtp: None,
            wave: index as u8 + 1,
            duration: u32::from(samples).div_ceil(24),
            level: magnitude.max(0) as u16,
        })
    }
    /// Invalidate queued slices before freeing a waveform or draining work.
    pub fn cancel(&mut self) {
        self.current = -1;
        self.next = Effect::default();
        self.gain_pending = false;
        self.sequence = self.sequence.wrapping_add(1);
    }

    /// Block new requests and cancel pending work before suspend or removal.
    pub fn quiesce(&mut self) {
        self.shutting_down = true;
        self.cancel();
    }

    /// Upload resets gain to the amplitude of this effect.
    pub fn upload(&mut self, id: usize, e: Effect) -> HwResult<bool> {
        *self.slots.get_mut(id).ok_or(HwError::Invalid)? = e;
        self.gain = e.level;
        let replacing = self.next.rtp == Some(id);
        if replacing {
            self.cancel();
        }
        Ok(replacing)
    }
    /// Coalesce updates without losing the gain for the next slice.
    pub fn set_gain(&mut self, level: u16) {
        self.gain = level.min(32767);
        self.next.level = self.gain;
        self.gain_pending = true;
    }
    /// Consume one pending gain update.
    pub fn take_gain(&mut self) -> Option<u8> {
        core::mem::take(&mut self.gain_pending).then(|| hw_gain(self.next.level))
    }
    /// Publish a sysfs or FF request.
    pub fn submit(&mut self, id: i32, e: Effect) -> HwResult {
        if self.shutting_down {
            return Err(HwError::Io);
        }
        if self.samples[0] == 0 {
            return Err(HwError::Again);
        }
        self.next = e;
        self.current = id;
        self.sequence = self.sequence.wrapping_add(1);
        Ok(())
    }
    /// Ignore stale stop requests for another effect.
    pub fn play(&mut self, id: i32, value: i32) -> HwResult<bool> {
        let mut e = *self.slots.get(id as usize).ok_or(HwError::Invalid)?;
        if value < 0 {
            return Err(HwError::Invalid);
        }
        if value == 0 && id != self.current {
            return Ok(false);
        }
        e.level = self.gain;
        if value == 0 || e.level == 0 {
            e.duration = 0
        }
        self.submit(if value == 0 { -1 } else { id }, e)?;
        Ok(true)
    }
}

/// Map FF amplitude to the stock 1..=128 gain range.
pub fn hw_gain(level: u16) -> u8 {
    (u32::from(level) * 128).div_ceil(32767).clamp(1, 128) as u8
}
/// Apply a live gain without restarting playback.
pub fn gain(bus: &mut impl I2cBus, value: u8) -> HwResult {
    write(bus, GAIN, value.clamp(1, 128))
}

/// No pre-trigger delay. A click plays once, only sustain may loop.
pub fn launch(bus: &mut impl I2cBus, e: Effect, samples: &[u16; WAVES]) -> HwResult<u32> {
    let n = u32::from(
        *samples
            .get(usize::from(e.wave.wrapping_sub(1)))
            .ok_or(HwError::Invalid)?,
    );
    if n == 0 || e.duration == 0 || e.duration > 15000 {
        return Err(HwError::Invalid);
    }
    let cycles = if usize::from(e.wave) == WAVES {
        (e.duration * 24).div_ceil(n).clamp(1, 15)
    } else {
        1
    };
    write(bus, SEQ1, e.wave)?;
    write(bus, SEQ2, 0)?;
    write(bus, LOOP, (cycles.saturating_sub(1) as u8) << 4)?;
    gain(bus, hw_gain(e.level))?;
    write(bus, CTRL, 0x42)?;
    write(bus, GO, 1)?;
    Ok(e.duration.min((cycles * n).div_ceil(24)))
}

/// Sleep only while the motor is actually decelerating. Return the DONE bit.
pub fn stop(bus: &mut (impl I2cBus + Delay)) -> HwResult<bool> {
    let status = read(bus, INT)?;
    let mut idle = read(bus, STATE)? & 15 == 0;
    if !idle {
        write(bus, GO, 0)?;
        for _ in 0..40 {
            if read(bus, STATE)? & 15 == 0 {
                idle = true;
                break;
            }
            bus.delay_us(250);
        }
    }
    write(bus, CTRL, STANDBY)?;
    if status & HARD_FAULTS != 0 {
        Err(HwError::Io)
    } else if !idle {
        Err(HwError::Timeout)
    } else {
        Ok(status & 1 != 0)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mock::MockI2c;
    use std::vec;

    #[derive(Default)]
    struct TimedBus(MockI2c, crate::mock::MockDelay);
    impl I2cBus for TimedBus {
        fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
            self.0.write_read(addr, tx, rx)
        }
    }
    impl Delay for TimedBus {
        fn delay_us(&mut self, us: u32) {
            self.1.delay_us(us)
        }
    }

    #[test]
    fn board_vmax_and_rtp_map_are_bounded() {
        assert_eq!([0, 7, 15, 16, u32::MAX].map(vmax), [0, 7, 15, 15, 15]);
        let mut b = MockI2c::default();
        b.replies.push_back(Ok(vec![]));
        set_vmax(&mut b, 255).unwrap();
        assert_eq!(b.log[0].1, [BST_VOL, 0x5e]);
        assert_eq!(rtp_name(0), Ok(c"aw8697_rtp_1.bin"));
        assert_eq!(rtp_name(11), Ok(c"AcousticGuitar_RTP.bin"));
        assert_eq!(rtp_name(186), Ok(c"keyboard_linear_up_rtp.bin"));
        assert_eq!(rtp_name(187), Ok(c"aw8697_rtp.bin"));
        assert_eq!(rtp_name(188), Err(HwError::Invalid));
        assert_eq!(Rtp::duration(0), Err(HwError::Invalid));
        assert_eq!(Rtp::duration(720001), Err(HwError::Invalid));
        assert_eq!(Rtp::duration(513), Ok(22));
    }

    fn prime(b: &mut MockI2c, data: &[u8]) -> Rtp {
        b.replies.extend((0..5).map(|_| Ok(vec![])));
        b.replies.extend([
            Ok(vec![1]),
            Ok(vec![]),
            Ok(vec![]),
            Ok(vec![0]),
            Ok(vec![]),
            Ok(vec![FIFO_AF]),
        ]);
        let r = Rtp::start(b, data, 32767, 1).unwrap();
        assert_eq!(r.sent, BURST);
        assert_eq!(b.log[0].1, [0x23, 2]);
        assert_eq!(b.log[2].1, [0x25, 6]);
        assert_eq!(b.log[6].1, [CTRL, 0x46]);
        assert_eq!(b.log[7].1, [GO, 1]);
        assert_eq!(b.log[9].1[0], RTP_DATA);
        assert_eq!(&b.log[9].1[1..], &data[..BURST]);
        r
    }

    #[test]
    fn rtp_refill_waits_for_drain_then_stops() {
        let mut b = TimedBus::default();
        let mut data = [42; BURST + 1];
        data[BURST] = 77;
        let mut r = prime(&mut b.0, &data);
        b.0.replies
            .extend([Ok(vec![0]), Ok(vec![8]), Ok(vec![0]), Ok(vec![])]);
        assert_eq!(r.poll(&mut b, &data, 9), Ok(false));
        assert_eq!(r.sent, data.len());
        assert_eq!(b.0.log.last().unwrap().1, [RTP_DATA, 77]);
        b.0.replies
            .extend([Ok(vec![1]), Ok(vec![0]), Ok(vec![0]), Ok(vec![])]);
        assert_eq!(r.poll(&mut b, &data, 25), Ok(true));
        assert_eq!(stop(&mut b), Ok(false));
        assert_eq!(b.0.log.last().unwrap().1, [CTRL, STANDBY]);
    }

    #[test]
    fn rtp_underrun_fault_and_stuck_fifo_are_terminal() {
        let data = [1; BURST + 1];
        for (status, state, error) in [
            (1, 8, HwError::Io),
            (0, 0, HwError::Io),
            (4, 8, HwError::Io),
            (0, 8, HwError::Timeout),
        ] {
            let mut b = MockI2c::default();
            let mut r = prime(&mut b, &data);
            b.replies.extend([Ok(vec![status]), Ok(vec![state])]);
            assert_eq!(r.poll(&mut b, &data, 200), Err(error));
            assert_eq!(r.sent, BURST);
        }
    }

    #[test]
    fn rtp_replacement_stop_and_suspend_cancel_continuations() {
        let mut q = Requests {
            samples: [24; WAVES],
            ..Default::default()
        };
        let e = Effect {
            rtp: Some(0),
            duration: 123,
            level: 100,
            wave: 0,
        };
        assert_eq!(q.upload(0, e), Ok(false));
        q.play(0, 1).unwrap();
        assert_eq!(q.upload(0, e), Ok(true));
        assert_eq!(q.next, Effect::default());
        q.play(0, 1).unwrap();
        q.play(0, 0).unwrap();
        assert_eq!(q.next.duration, 0);
        q.play(0, 1).unwrap();
        let seq = q.sequence;
        q.quiesce();
        assert_ne!(q.sequence, seq);
        assert_eq!(q.next, Effect::default());
        assert_eq!(q.play(0, 1), Err(HwError::Io));
        q.shutting_down = false;
        assert_eq!(q.play(0, 0), Ok(false));
    }

    #[test]
    fn completed_click_needs_no_delay() {
        let mut bus = TimedBus::default();
        bus.0.replies.extend([Ok(vec![1]), Ok(vec![0]), Ok(vec![])]);
        assert_eq!(stop(&mut bus), Ok(true));
        assert_eq!(bus.1.elapsed_us, 0);
        assert_eq!(
            bus.0.log,
            [
                (ADDR, vec![INT], 1),
                (ADDR, vec![STATE], 1),
                (ADDR, vec![CTRL, STANDBY], 0)
            ]
        );
    }
    #[test]
    fn stop_active_and_check_faults() {
        let mut bus = TimedBus::default();
        bus.0.replies.extend([
            Ok(vec![2]),
            Ok(vec![1]),
            Ok(vec![]),
            Ok(vec![1]),
            Ok(vec![0]),
            Ok(vec![]),
        ]);
        assert_eq!(stop(&mut bus), Err(HwError::Io));
        assert_eq!(bus.0.log[2], (ADDR, vec![GO, 0], 0));
        assert_eq!(bus.1.elapsed_us, 250);
    }
    #[test]
    fn stop_timeout_forces_standby() {
        let mut bus = TimedBus::default();
        bus.0.replies.extend([Ok(vec![0]), Ok(vec![1]), Ok(vec![])]);
        bus.0.replies.extend((0..40).map(|_| Ok(vec![1])));
        bus.0.replies.push_back(Ok(vec![]));
        assert_eq!(stop(&mut bus), Err(HwError::Timeout));
        assert_eq!(bus.1.elapsed_us, 10000);
        assert_eq!(bus.0.log.last(), Some(&(ADDR, vec![CTRL, STANDBY], 0)));
    }
    fn image() -> [u8; IMAGE_SIZE] {
        let mut fw = [0; IMAGE_SIZE];
        fw[..4].copy_from_slice(&[0xe0, 0x10, 8, 0]);
        let mut next = BASE_ADDR + 45;
        for i in 0..WAVES {
            let end = if i == WAVES - 1 { END - 1 } else { next + 24 };
            fw[5 + 4 * i..7 + 4 * i].copy_from_slice(&next.to_be_bytes());
            fw[7 + 4 * i..9 + 4 * i].copy_from_slice(&end.to_be_bytes());
            next = end + 1;
        }
        seal(&mut fw);
        fw
    }
    fn seal(fw: &mut [u8]) {
        fw[49..].fill(0);
        let mut left = fw[2..49]
            .iter()
            .fold(0xe010usize, |a, b| a - usize::from(*b));
        for b in &mut fw[49..] {
            *b = left.min(255) as u8;
            left -= usize::from(*b)
        }
    }
    #[test]
    fn waveform_boundaries() {
        let fw = image();
        let samples = parse(&fw).unwrap();
        assert_eq!(samples[0], 25);
        assert_eq!(samples.iter().sum::<u16>(), 3573);
        assert_eq!(parse(&fw[..3621]), Err(HwError::Invalid));
        for offset in [0, 2, 5, 6, 7, 8, 47, 48, 101] {
            let mut bad = fw;
            bad[offset] ^= 1;
            if offset < 49 {
                seal(&mut bad)
            }
            assert_eq!(parse(&bad), Err(HwError::Invalid));
        }
    }
    #[test]
    fn readback_and_tuning() {
        let fw = image();
        let mut b = MockI2c::default();
        b.replies.extend((0..3625).map(|_| Ok(vec![])));
        b.replies.extend(fw[4..].iter().map(|v| Ok(vec![*v])));
        b.replies.extend((0..26).map(|_| Ok(vec![])));
        assert_eq!(load(&mut b, &fw), parse(&fw));
        assert_eq!(b.log[0], (ADDR, vec![CTRL, 0x21], 0));
        assert_eq!(b.log[1], (ADDR, vec![BASE, 8], 0));
        assert_eq!(b.log[3625], (ADDR, vec![RAM_DATA], 1));
        assert_eq!(b.log[7243], (ADDR, vec![CTRL, STANDBY], 0));
        assert_eq!(b.log.last(), Some(&(ADDR, vec![DETCTRL, 0x20], 0)));
        assert!(b.replies.is_empty());
    }
    #[test]
    fn failed_write_exits_load_mode() {
        let mut b = MockI2c::default();
        b.replies
            .extend([Ok(vec![]), Err(HwError::Again), Ok(vec![])]);
        assert_eq!(load(&mut b, &image()), Err(HwError::Again));
        assert_eq!(b.log[2], (ADDR, vec![CTRL, STANDBY], 0));
    }
    #[test]
    fn pending_gain_is_consumed_once() {
        let mut q = Requests::default();
        assert_eq!(q.take_gain(), None);
        q.set_gain(1);
        q.set_gain(16383);
        assert!(q.gain_pending);
        assert_eq!(q.next.level, 16383);
        let mut b = MockI2c::default();
        b.replies.push_back(Ok(vec![]));
        gain(&mut b, q.take_gain().unwrap()).unwrap();
        assert_eq!(b.log, [(ADDR, vec![GAIN, 64], 0)]);
        assert_eq!(q.take_gain(), None);
        q.set_gain(u16::MAX);
        assert_eq!(q.take_gain(), Some(128));
        q.set_gain(0);
        assert_eq!(q.take_gain(), Some(1));
    }
    #[test]
    fn click_has_one_cycle_and_immediate_boost() {
        let mut q = Requests::default();
        assert_eq!(q.click(0, 1), Err(HwError::Again));
        q.samples = parse(&image()).unwrap();
        let e = q.click(0, 32767).unwrap();
        assert_eq!(e.duration, 2);
        q.upload(0, e).unwrap();
        assert_eq!(q.play(0, 1), Ok(true));
        assert_eq!(q.play(1, 0), Ok(false));
        let mut b = MockI2c::default();
        b.replies.extend((0..6).map(|_| Ok(vec![])));
        assert_eq!(launch(&mut b, q.next, &q.samples), Ok(2));
        assert_eq!(
            b.log,
            [[7, 1], [8, 0], [15, 0], [0x39, 128], [4, 0x42], [5, 1]].map(|p| (
                ADDR,
                p.to_vec(),
                0
            ))
        );
        assert_eq!(q.play(0, 0), Ok(true));
        assert_eq!(q.next.duration, 0);
    }
    #[test]
    fn sustain_limit_and_error_short_circuit() {
        let mut b = MockI2c::default();
        b.replies.extend((0..6).map(|_| Ok(vec![])));
        let e = Effect {
            rtp: None,
            wave: 11,
            level: 1,
            duration: 15000,
        };
        assert_eq!(launch(&mut b, e, &[24; 11]), Ok(15));
        assert_eq!(b.log[2].1, [LOOP, 0xe0]);
        assert_eq!(launch(&mut b, e, &[24; 11]), Err(HwError::Io));
        assert_eq!(b.log.len(), 7);
    }
}
