// SPDX-License-Identifier: GPL-2.0-only
#![deny(unsafe_op_in_unsafe_fn)]
//! Rust camera sensor power, calibration and DW9800VAF controls.

mod af;
mod api;
#[path = "../../hw/src/cam_sensor.rs"]
pub mod cam_sensor;
mod eeprom;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
mod power;
mod sensor_info;
mod sensors;
mod tables;

use kernel::{bindings as b, error, prelude::*};
use kmi::misc::{Misc, Operations};

module! {
    type: ChopinCamSensor,
    name: "chopin_cam_sensor",
    authors: ["Chopin"],
    description: "Chopin camera sensor, EEPROM and VCM driver",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-camera-sensor-v1", "of:N*T*Cxiaomi,chopin-camera-sensor-v1C*"],
}

static CAMERA_NODE: Misc = Misc::new();
static AF_NODE: Misc = Misc::new();
static CAMERA_DRIVER: kmi::platform::PlatformDriver = kmi::platform::PlatformDriver::new();
static CAMERA_MATCH: kmi::platform::Matches<2> =
    kmi::platform::Matches::new([c"xiaomi,chopin-camera-sensor-v1", c""]);

unsafe extern "C" fn camera_ioctl(file: *mut b::file, cmd: u32, arg: usize) -> isize {
    api::camera_ioctl(file, cmd, arg)
}

unsafe extern "C" fn af_ioctl(_file: *mut b::file, cmd: u32, arg: usize) -> isize {
    af::ioctl(cmd, arg)
}

struct ChopinCamSensor;
impl kernel::Module for ChopinCamSensor {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            power::init();
            let rc = CAMERA_DRIVER.register(
                owner.as_ptr(),
                c"chopin-camera-sensor",
                CAMERA_MATCH.as_ptr(),
                power::probe,
                Some(power::remove),
            );
            if rc < 0 {
                return Err(error::Error::from_errno(rc));
            }
            CAMERA_NODE.init_ops(
                owner.as_ptr(),
                c"kd_camera_hw",
                Operations {
                    ioctl: Some(camera_ioctl),
                    release: Some(power::release),
                    compat_ioctl: Some(b::compat_ptr_ioctl),
                    ..Default::default()
                },
            );
            let rc = CAMERA_NODE.register(core::ptr::null_mut());
            if rc < 0 {
                CAMERA_DRIVER.unregister();
                return Err(error::Error::from_errno(rc));
            }
            AF_NODE.init_ops(
                owner.as_ptr(),
                c"MAINAF",
                Operations {
                    open: Some(af::open),
                    release: Some(af::release),
                    ioctl: Some(af_ioctl),
                    compat_ioctl: Some(b::compat_ptr_ioctl),
                    ..Default::default()
                },
            );
            let rc = AF_NODE.register(core::ptr::null_mut());
            if rc < 0 {
                CAMERA_NODE.unregister();
                CAMERA_DRIVER.unregister();
                return Err(error::Error::from_errno(rc));
            }
            let rc = eeprom::register(owner.as_ptr());
            if rc < 0 {
                AF_NODE.unregister();
                CAMERA_NODE.unregister();
                CAMERA_DRIVER.unregister();
                return Err(error::Error::from_errno(rc));
            }
        }
        Ok(Self)
    }
}

impl Drop for ChopinCamSensor {
    fn drop(&mut self) {
        unsafe {
            eeprom::unregister();
            AF_NODE.unregister();
            CAMERA_NODE.unregister();
            CAMERA_DRIVER.unregister();
        }
    }
}
