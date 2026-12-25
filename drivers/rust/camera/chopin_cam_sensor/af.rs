// SPDX-License-Identifier: GPL-2.0-only
//! MAINAF file lifetime and regulator ownership, protected by CAMERA.
use crate::{
    cam_sensor::{CameraRail, Motor, Position},
    hw_traits::{Delay, HwResult},
    power,
    sensors::Bus,
};
use kernel::bindings as b;
enum State {
    Off,
    Powered,
    Active(Position),
}
pub(crate) struct Focus {
    motor: Motor,
    state: State,
    users: u8,
    inf: u32,
    limit: u32,
}
impl Focus {
    pub(crate) fn new(motor: Motor) -> Self {
        Self {
            motor,
            state: State::Off,
            users: 0,
            inf: 0,
            limit: 1023,
        }
    }
    pub(crate) fn park(&mut self, bus: &mut Bus) -> HwResult {
        let result = match self.state {
            State::Off => return Ok(()),
            State::Active(pos) => self.motor.park(bus, pos),
            State::Powered => Ok(()),
        };
        self.state = State::Powered;
        power::rail(CameraRail::Focus, false)?;
        self.state = State::Off;
        result
    }
    fn move_to(&mut self, bus: &mut Bus, pos: Position) -> HwResult {
        if !(self.inf..=self.limit).contains(&pos.value()) {
            return Err(crate::hw_traits::HwError::Invalid);
        }
        if matches!(self.state, State::Off) {
            power::rail(CameraRail::Focus, true)?;
            self.state = State::Powered;
            bus.delay_us(5000);
        }
        if matches!(self.state, State::Powered) {
            match self.motor.init(bus) {
                Ok(initial) => self.state = State::Active(initial),
                Err(e) => return self.park(bus).and(Err(e)),
            }
        }
        self.motor.move_to(bus, pos)?;
        self.state = State::Active(pos);
        Ok(())
    }
}
pub(crate) unsafe extern "C" fn open(_: *mut b::inode, _: *mut b::file) -> i32 {
    power::focus(|af, _, _| {
        if af.users >= 16 {
            return -(b::EMFILE as i32);
        }
        af.users += 1;
        0
    })
}
pub(crate) unsafe extern "C" fn release(_: *mut b::inode, _: *mut b::file) -> i32 {
    power::focus(|af, bus, _| {
        af.users = af.users.saturating_sub(1);
        if af.users == 0 {
            power::errno(af.park(bus))
        } else {
            0
        }
    })
}
pub(crate) fn ioctl(cmd: u32, arg: usize) -> isize {
    if (cmd >> 8) & 255 != 65 {
        return -(b::ENOTTY as isize);
    }
    let nr = cmd & 255;
    match nr {
        0 => {
            let mut info = [0u32; 4];
            let rc = power::focus(|af, _, _| {
                let pos = match af.state {
                    State::Active(pos) => pos.value(),
                    _ => 512,
                };
                info = [
                    pos,
                    af.limit,
                    af.inf,
                    u32::from_le_bytes([1, u8::from(af.users > 0), 1, 0]),
                ];
                0
            });
            if rc < 0 {
                return rc as isize;
            }
            if unsafe { super::api::copy_to_user(arg, info.as_ptr().cast(), 16) } {
                0
            } else {
                -(b::EFAULT as isize)
            }
        }
        1..=3 => {
            let Ok(pos) = Position::new(arg) else {
                return -(b::EINVAL as isize);
            };
            power::focus(|af, bus, held| match nr {
                2 => {
                    af.inf = pos.value();
                    0
                }
                3 => {
                    af.limit = pos.value();
                    0
                }
                _ if !held => -(b::EHOSTDOWN as i32),
                _ => power::errno(af.move_to(bus, pos)),
            }) as isize
        }
        10 | 17 => {
            let mut name = [0u8; 32];
            if !unsafe { super::api::copy_from_user(name.as_mut_ptr().cast(), arg, 32) } {
                return -(b::EFAULT as isize);
            }
            let end = name.iter().position(|&c| c == 0).unwrap_or(32);
            let motor = if name[..end].eq_ignore_ascii_case(b"DW9800VAF") {
                Motor::Dw9800v
            } else if name[..end].eq_ignore_ascii_case(b"GT9772AF") {
                Motor::Gt9772
            } else {
                return if nr == 17 { 0 } else { -(b::ENODEV as isize) };
            };
            if nr == 10 {
                return power::focus(|af, _, _| {
                    if !matches!(af.state, State::Off) && motor != af.motor {
                        return -(b::EBUSY as i32);
                    }
                    af.motor = motor;
                    1
                }) as isize;
            }
            name[..end].make_ascii_lowercase();
            name[end..].fill(0);
            if unsafe { super::api::copy_to_user(arg, name.as_ptr().cast(), 32) } {
                1
            } else {
                -(b::EFAULT as isize)
            }
        }
        11 => {
            power::focus(|af, bus, _| af.park(bus).map_or_else(|e| e.to_errno(), |()| 1)) as isize
        }
        13 | 16 => 0,
        _ => -(b::ENOTTY as isize),
    }
}
