// SPDX-License-Identifier: GPL-2.0-only
use super::*;

const ABS_MT_TRACKING_ID: u32 = 0x39;
pub(super) const BTN_TOUCH: u32 = 0x14a;

// SAFETY: callers hold the I/O mutex and input remains registered.
pub(super) unsafe fn release(p: &Panel) {
    unsafe {
        for i in 0..touch::SLOTS {
            input::input_mt_slot(p.input, i as i32);
            input::input_report_abs(p.input, ABS_MT_TRACKING_ID, -1);
        }
        input::input_mt_sync_frame(p.input);
        input::input_report_key(p.input, BTN_TOUCH, 0);
        input::input_sync(p.input);
    }
}
pub(super) unsafe fn report(p: &mut Panel) {
    let Ok(packet) = p.chip.packet(&mut p.bus) else {
        return;
    };
    unsafe {
        if p.display.mode == touch::PanelMode::GestureWake {
            if touch::double_click(&packet) {
                for down in [1, 0] {
                    input::input_report_key(p.input, KEY_WAKEUP, down);
                    input::input_sync(p.input);
                }
            }
            return;
        }
        if let Some(changed) = p.display.palm_event(&packet) {
            if changed {
                sysfs::DEVICE.notify(c"palm_sensor");
            }
            return;
        }
        let Some(slots) = touch::decode(&packet) else {
            return;
        };
        p.display.slots = slots;
        let mut any = false;
        for (i, slot) in p.display.slots.iter().enumerate() {
            input::input_mt_slot(p.input, i as i32);
            let active = slot.pressure != 0;
            input::input_mt_report_slot_state(p.input, MT_TOOL_FINGER, active);
            if active {
                any = true;
                input::input_report_abs(p.input, ABS_MT_POSITION_X, i32::from(slot.x));
                input::input_report_abs(p.input, ABS_MT_POSITION_Y, i32::from(slot.y));
                input::input_report_abs(p.input, ABS_MT_TOUCH_MAJOR, i32::from(slot.width));
                input::input_report_abs(p.input, ABS_MT_PRESSURE, i32::from(slot.pressure));
            }
        }
        input::input_mt_sync_frame(p.input);
        input::input_report_key(p.input, BTN_TOUCH, i32::from(any));
        input::input_sync(p.input);
    }
}
