// SPDX-License-Identifier: GPL-2.0-only
//! batterysecret owns digest verification. Keep its challenge, reply, verdict
//! and post-verification capability refresh in the same PD connection.
use super::*;

use pmu::watts;
pub(super) unsafe extern "C" fn show(
    _: *mut b::device,
    attr: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    let key = unsafe { kmi::ffi::c_bytes((*attr).attr.name) };
    macro_rules! emit {
        ($fmt:expr $(,$arg:expr)*)=>{{unsafe {b::sysfs_emit(buf,$fmt.as_ptr() $(,$arg)*) as isize}}}
    }
    transaction(|e| {
        let i = info();
        let (r, suspended, level, ffc, night) =
            hw(|h| (h.report, h.suspend, h.level, h.ffc, h.night));
        let pd = matches!(r.kind, 6 | 8);
        let w = watts(i);
        let apdo = r.kind == 8 || w != 0;
        if matches!(key, b"adapter_svid" | b"adapter_id") {
            e.identify(i)?;
        }
        let a = &mut e.auth;
        Ok(match key {
            b"name" => emit!(c"pd_adapter\n"),
            b"adapter_svid" => emit!(c"%04x\n", u32::from(a.vid)),
            b"adapter_id" => emit!(c"%08x\n", u32::from(a.pid)),
            b"current_pr" => emit!(
                c"%s\n",
                if !i.attached {
                    c"none"
                } else if i.is_sink {
                    c"sink"
                } else {
                    c"source"
                }
                .as_ptr()
            ),
            b"current_state" => emit!(
                c"%s\n",
                if !i.pd_ready {
                    c"UNKNOWN"
                } else if i.is_sink {
                    c"SNK_Ready"
                } else {
                    c"SRC_Ready"
                }
                .as_ptr()
            ),
            b"verify_process" => emit!(c"%d\n", i32::from(a.verifying)),
            b"usbpd_verifed" | b"pd_authentication" => emit!(c"%d\n", i32::from(a.verified)),
            b"request_vdm_cmd" => {
                let (cmd, [v, x, y, z]) = a.response(i.uvdm_connected);
                match cmd {
                    1 => emit!(c"1,%x\n", v),
                    2 => emit!(c"2,%u\n", (v & 65535) * 10000),
                    3 => emit!(c"3,%u\n", (v & 65535) * 10),
                    5 => {
                        emit!(c"5,%08x%08x%08x%08x\n", v, x, y, z)
                    }
                    n => emit!(c"%u,Null\n", u32::from(n)),
                }
            }
            [b'p', b'd', b'o', n @ b'1'..=b'7'] => {
                let idx = usize::from(n - b'1');
                let word = if i.attached && i.is_sink && idx < usize::from(i.nr_source_caps) {
                    i.source_caps.get(idx).copied().unwrap_or(0)
                } else {
                    0
                };
                emit!(c"%08x\n", word)
            }
            b"real_type" => emit!(
                c"%s\n",
                match r.kind {
                    6 | 8 => c"USB_PD",
                    2 if r.mv >= 9000 => c"USB_HVDCP",
                    2 => c"USB_DCP",
                    3 => c"USB_CDP",
                    5 => c"USB_C",
                    1 => c"USB",
                    _ => c"Unknown",
                }
                .as_ptr()
            ),
            b"pd_active" => emit!(c"%d\n", r.pd_active()),
            b"pd_type" => emit!(
                c"%d\n",
                if !pd {
                    0
                } else if apdo {
                    3
                } else {
                    2
                }
            ),
            b"apdo_max" => {
                let tier = pmu::tier(w);
                emit!(c"%u\n", tier)
            }
            b"quick_charge_type" => {
                let q = r.quick_charge(
                    !suspended && r.present && supply::quick_charge_available()?,
                    a.verified,
                    w,
                );
                emit!(c"%d\n", q)
            }
            b"fastcharge_mode" => emit!(c"%d\n", i32::from(ffc || r.kind == 8 || r.mv >= 9000)),
            b"input_current_now" => emit!(
                c"%d\n",
                if suspended {
                    0
                } else {
                    r.ma.saturating_mul(1000)
                }
            ),
            b"input_suspend" => emit!(c"%d\n", i32::from(suspended)),
            b"charge_control_limit" => emit!(c"%u\n", level as u32),
            b"charge_control_limit_max" => emit!(c"16\n"),
            b"night_charging" => emit!(c"%d\n", i32::from(night)),
            _ => return Err(EINVAL),
        })
    })
    .unwrap_or_else(|e| e as isize)
}
pub(super) unsafe extern "C" fn store(
    _: *mut b::device,
    attr: *mut b::device_attribute,
    buf: *const c_char,
    n: usize,
) -> isize {
    let key = unsafe { kmi::ffi::c_bytes((*attr).attr.name) };
    let raw = unsafe { core::slice::from_raw_parts(buf.cast::<u8>(), n) };
    let data = crate::hw_traits::sysfs_text(raw);
    let result = transaction(|e| match key {
        b"request_vdm_cmd" => e.command(data),
        b"usbpd_verifed" | b"pd_authentication" => e.verdict(data),
        b"charge_control_limit" => {
            let level = match data {
                [d @ b'0'..=b'9'] => d - b'0',
                [b'1', d @ b'0'..=b'6'] => 10 + (d - b'0'),
                _ => return Err(EINVAL),
            };
            supply::limit(usize::from(level))
        }
        _ => {
            let on = match data {
                b"0" => false,
                b"1" => true,
                _ => return Err(EINVAL),
            };
            match key {
                b"verify_process" => e.verifying(on)?,
                b"input_suspend" => e.input_suspend(on)?,
                b"night_charging" => hw(|h| h.night = on),
                _ => return Err(EINVAL),
            }
            Ok(())
        }
    });
    match key {
        b"verify_process" => {
            kmi::profile::lab_info!(
                "67W verify_process on={} rc={}\n",
                data == b"1",
                result.err().unwrap_or(0)
            );
        }
        b"usbpd_verifed" | b"pd_authentication" => {
            kmi::profile::lab_info!(
                "67W verdict on={} rc={}\n",
                data == b"1",
                result.err().unwrap_or(0)
            );
        }
        _ => {}
    }
    kick();
    result.map_or_else(|e| e as isize, |()| n as isize)
}
