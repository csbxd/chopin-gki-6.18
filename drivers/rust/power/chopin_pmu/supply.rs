// SPDX-License-Identifier: GPL-2.0-only
use super::*;
use kmi::thermal::*;

use pmu::Report;
#[allow(improper_ctypes)]
unsafe extern "C" {
    fn power_supply_register(
        parent: *mut b::device,
        desc: *const power_supply_desc,
        cfg: *const power_supply_config,
    ) -> *mut power_supply;
    fn power_supply_unregister(p: *mut power_supply);
    fn of_find_node_opts_by_path(
        path: *const c_char,
        opts: *mut *const c_char,
    ) -> *mut b::device_node;
    fn devm_extcon_dev_allocate(parent: *mut b::device, cables: *const u32) -> *mut c_void;
    fn devm_extcon_dev_register(parent: *mut b::device, edev: *mut c_void) -> i32;
    fn extcon_set_state_sync(edev: *mut c_void, cable: u32, state: bool) -> i32;
}

static PROPS: [power_supply_property; 8] = [
    POWER_SUPPLY_PROP_PRESENT,
    POWER_SUPPLY_PROP_ONLINE,
    POWER_SUPPLY_PROP_USB_TYPE,
    POWER_SUPPLY_PROP_CURRENT_MAX,
    POWER_SUPPLY_PROP_VOLTAGE_MAX,
    POWER_SUPPLY_PROP_VOLTAGE_NOW,
    POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT,
    POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX,
];
static USB: Storage<*mut power_supply> = Storage::zeroed();
static AC: Storage<*mut power_supply> = Storage::zeroed();
static BAT: Storage<*mut power_supply> = Storage::zeroed();
static USB_DESC: Storage<power_supply_desc> = Storage::zeroed();
static AC_DESC: Storage<power_supply_desc> = Storage::zeroed();
static CLASS: Storage<*mut b::class> = Storage::zeroed();
static ADAPTER: Storage<*mut b::device> = Storage::zeroed();
static CDEV: Storage<*mut thermal_cooling_device> = Storage::zeroed();
static EXT: Storage<*mut c_void> = Storage::zeroed();
static CABLES: [u32; 3] = [1, 2, 0];
static LAST: Storage<(Report, bool, bool, bool, usize)> = Storage::zeroed();

unsafe extern "C" fn get_property(
    psy: *mut power_supply,
    p: power_supply_property,
    v: *mut power_supply_propval,
) -> i32 {
    let mains = unsafe { power_supply_get_drvdata(psy) } == AC_DESC.ptr().cast();
    let (r, inhibit, level) = hw(|h| (h.report, h.suspend, h.level));
    let value = match p {
        POWER_SUPPLY_PROP_PRESENT => i32::from(r.present && (!mains || r.mains())),
        POWER_SUPPLY_PROP_ONLINE => i32::from(r.online(mains, inhibit)),
        POWER_SUPPLY_PROP_USB_TYPE => r.kind,
        POWER_SUPPLY_PROP_CURRENT_MAX => r.ma.saturating_mul(1000),
        POWER_SUPPLY_PROP_VOLTAGE_MAX | POWER_SUPPLY_PROP_VOLTAGE_NOW => r.mv.saturating_mul(1000),
        POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT => level as i32,
        POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX => 16,
        _ => return EINVAL,
    };
    unsafe {
        (*v).intval = value;
    }
    0
}
unsafe extern "C" fn set_property(
    _: *mut power_supply,
    p: power_supply_property,
    v: *const power_supply_propval,
) -> i32 {
    if p != POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT {
        return EINVAL;
    }
    errno(limit(unsafe { (*v).intval } as usize))
}
unsafe extern "C" fn writable(_: *mut power_supply, p: power_supply_property) -> i32 {
    i32::from(p == POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT)
}
pub(super) fn limit(value: usize) -> Io {
    hw(|h| h.limit(value))
}
unsafe extern "C" fn max_state(_: *mut thermal_cooling_device, v: *mut usize) -> i32 {
    unsafe {
        *v = 16;
    }
    0
}
unsafe extern "C" fn cur_state(_: *mut thermal_cooling_device, v: *mut usize) -> i32 {
    unsafe {
        *v = hw(|h| h.level);
    }
    0
}
unsafe extern "C" fn set_state(_: *mut thermal_cooling_device, v: usize) -> i32 {
    errno(limit(v))
}
static OPS: thermal_cooling_device_ops = thermal_cooling_device_ops {
    get_max_state: Some(max_state),
    get_cur_state: Some(cur_state),
    set_cur_state: Some(set_state),
    get_requested_power: None,
    state2power: None,
    power2state: None,
    __kabi_reserved1: 0,
};

struct Group<const N: usize> {
    entries: Storage<[b::device_attribute; N]>,
    attrs: Storage<[*mut b::attribute; N]>,
    group: Storage<b::attribute_group>,
    groups: Storage<[*const b::attribute_group; 2]>,
}
impl<const N: usize> Group<N> {
    const fn new() -> Self {
        Self {
            entries: Storage::zeroed(),
            attrs: Storage::zeroed(),
            group: Storage::zeroed(),
            groups: Storage::zeroed(),
        }
    }
    // Called once at probe, before callbacks are published.
    unsafe fn init(&'static self, keys: &[(&'static CStr, bool)]) -> Io {
        if keys.len() >= N {
            return Err(EINVAL);
        }
        unsafe {
            let attrs = self.attrs.ptr().cast::<*mut b::attribute>();
            for (idx, (name, rw)) in keys.iter().enumerate() {
                let e = self.entries.ptr().cast::<b::device_attribute>().add(idx);
                (*e).attr.name = name.as_ptr();
                (*e).attr.mode = if *rw {
                    if *name == c"input_suspend" {
                        0o660
                    } else {
                        0o644
                    }
                } else {
                    0o444
                };
                (*e).show = Some(adapter::show);
                (*e).store = if *rw { Some(adapter::store) } else { None };
                *attrs.add(idx) = &raw mut (*e).attr;
            }
            *attrs.add(keys.len()) = ptr::null_mut();
            (*self.group.ptr()).attrs = attrs;
            self.groups.ptr().write([self.group.ptr(), ptr::null()]);
        }
        Ok(())
    }
}
static SOURCE: Group<10> = Group::new();
static AUTH: Group<16> = Group::new();
static BATTERY: Group<5> = Group::new();

fn parent<T>(path: &CStr, fallback: *mut b::device, f: impl FnOnce(*mut b::device) -> T) -> T {
    // CONFIG_OF_DYNAMIC=n. Only of_find_device_by_node takes a device ref.
    unsafe {
        let np = of_find_node_opts_by_path(path.as_ptr(), ptr::null_mut());
        if np.is_null() {
            return f(fallback);
        }
        let pd = kmi::ffi::of_find_device_by_node(np);
        if pd.is_null() {
            return f(fallback);
        }
        let dev = &raw mut (*pd).dev;
        let out = f(dev);
        b::put_device(dev);
        out
    }
}
pub(super) fn register(dev: *mut b::device) -> Io {
    unsafe {
        LAST.ptr().write(Default::default());
        SOURCE.init(&[
            (c"real_type", false),
            (c"quick_charge_type", false),
            (c"pd_active", false),
            (c"pd_type", false),
            (c"fastcharge_mode", false),
            (c"input_current_now", false),
            (c"pd_authentication", true),
            (c"apdo_max", false),
            (c"input_suspend", true),
        ])?;
        BATTERY.init(&[
            (c"input_suspend", true),
            (c"charge_control_limit", true),
            (c"charge_control_limit_max", false),
            (c"night_charging", true),
        ])?;
        AUTH.init(&[
            (c"name", false),
            (c"adapter_id", false),
            (c"adapter_svid", false),
            (c"current_pr", false),
            (c"current_state", false),
            (c"verify_process", true),
            (c"usbpd_verifed", true),
            (c"request_vdm_cmd", true),
            (c"pdo1", false),
            (c"pdo2", false),
            (c"pdo3", false),
            (c"pdo4", false),
            (c"pdo5", false),
            (c"pdo6", false),
            (c"pdo7", false),
        ])?;
        for (path, name, ty, d, slot) in [
            (
                c"/mt_charger",
                c"usb",
                POWER_SUPPLY_TYPE_USB,
                USB_DESC.ptr(),
                USB.ptr(),
            ),
            (
                c"/battery",
                c"ac",
                POWER_SUPPLY_TYPE_MAINS,
                AC_DESC.ptr(),
                AC.ptr(),
            ),
        ] {
            (*d).name = name.as_ptr();
            (*d).type_ = ty;
            (*d).usb_types = 0x16f;
            (*d).properties = PROPS.as_ptr();
            (*d).num_properties = PROPS.len();
            (*d).get_property = Some(get_property);
            (*d).set_property = Some(set_property);
            (*d).property_is_writeable = Some(writable);
            let cfg = power_supply_config {
                fwnode: ptr::null_mut(),
                drv_data: d.cast(),
                attr_grp: SOURCE.groups.ptr().cast(),
                supplied_to: ptr::null_mut(),
                num_supplicants: 0,
                no_wakeup_source: false,
                __kabi_reserved1: 0,
            };
            slot.write(checked(parent(path, dev, |p| {
                power_supply_register(p, d, &cfg)
            }))?);
        }
        let class = checked(b::class_create(c"Charging_Adapter".as_ptr()))?;
        CLASS.ptr().write(class);
        ADAPTER
            .ptr()
            .write(checked(parent(c"/pd_adapter", dev, |p| {
                b::device_create_with_groups(
                    class,
                    p,
                    0,
                    ptr::null_mut(),
                    AUTH.groups.ptr().cast(),
                    c"pd_adapter".as_ptr(),
                )
            }))?);
        CDEV.ptr().write(checked(thermal_of_cooling_device_register(
            ptr::null_mut(),
            c"battery".as_ptr(),
            ptr::null_mut(),
            &OPS,
        ))?);
        let ext = checked(devm_extcon_dev_allocate(dev, CABLES.as_ptr()))?;
        check(devm_extcon_dev_register(dev, ext))?;
        EXT.ptr().write(ext);
        attach_battery();
    }
    Ok(())
}
// kmi::power_supply is opaque. Android 17 arm64 6.18.67 vmlinux BTF
// (pahole -F btf -C power_supply): drv_data 40, dev 48, changed_work 976.
// Only project the device, never borrow fields owned by the supply core.
#[repr(C)]
struct SupplyLayout {
    desc: *const power_supply_desc,
    supplied_to: *mut *mut c_char,
    num_supplicants: usize,
    supplied_from: *mut *mut c_char,
    num_supplies: usize,
    drv_data: *mut c_void,
    dev: b::device,
    tail: [u64; 38],
}
const _: () = {
    use core::mem::{align_of, offset_of, size_of};
    assert!(size_of::<SupplyLayout>() == size_of::<power_supply>());
    assert!(align_of::<SupplyLayout>() == align_of::<power_supply>());
    assert!(offset_of!(SupplyLayout, drv_data) == 40);
    assert!(offset_of!(SupplyLayout, dev) == 48);
    assert!(offset_of!(SupplyLayout, tail) == 976);
};
// Hold a supply reference until sysfs callbacks drain on removal.
unsafe fn battery_kobj(p: *mut power_supply) -> *mut b::kobject {
    unsafe { &raw mut (*p.cast::<SupplyLayout>()).dev.kobj }
}
pub(super) fn attach_battery() {
    unsafe {
        if !BAT.ptr().read().is_null() {
            return;
        }
        let p = power_supply_get_by_name(c"battery".as_ptr());
        if p.is_null() {
            return;
        }
        if b::sysfs_create_group(battery_kobj(p), BATTERY.group.ptr()) == 0 {
            BAT.ptr().write(p);
        } else {
            power_supply_put(p);
        }
    }
}
pub(super) fn quick_charge_available() -> Io<bool> {
    // Caller holds TX, serializing the borrowed reference with attach/teardown.
    let p = checked(unsafe { BAT.ptr().read() })?;
    let mut v = power_supply_propval { intval: 0 };
    unsafe {
        check(power_supply_get_property(
            p,
            POWER_SUPPLY_PROP_STATUS,
            &mut v,
        ))?;
        Ok(v.intval != 2 && battery()?.temperature_decic <= 580)
    }
}
pub(super) fn notify() {
    let new = hw(|h| (h.report, h.source, h.suspend, h.ffc, h.level));
    unsafe {
        let old = LAST.ptr().replace(new);
        if old == new {
            return;
        }
        if old.0.kind != new.0.kind {
            // The GKI core formats both sysfs type and POWER_SUPPLY_TYPE
            // directly from desc->type. Publish one aligned word under
            // TX before notifying readers, without re-registering USB.
            let ty = match new.0.kind {
                2 => POWER_SUPPLY_TYPE_USB_DCP,
                3 => POWER_SUPPLY_TYPE_USB_CDP,
                5 => POWER_SUPPLY_TYPE_USB_TYPE_C,
                6 | 8 => POWER_SUPPLY_TYPE_USB_PD,
                _ => POWER_SUPPLY_TYPE_USB,
            };
            ptr::write_volatile(&raw mut (*USB_DESC.ptr()).type_, ty);
        }
        let ext = EXT.ptr().read();
        if old.1 != new.1 || old.0.present != new.0.present {
            extcon_set_state_sync(ext, if new.1 { 1 } else { 2 }, false);
            extcon_set_state_sync(ext, if new.1 { 2 } else { 1 }, new.1 || new.0.present);
        }
        power_supply_changed(USB.ptr().read());
        power_supply_changed(AC.ptr().read());
        if !BAT.ptr().read().is_null() {
            power_supply_changed(BAT.ptr().read());
        }
    }
}
pub(super) fn unregister() {
    unsafe {
        let ext = EXT.ptr().replace(ptr::null_mut());
        if !ext.is_null() {
            extcon_set_state_sync(ext, 1, false);
            extcon_set_state_sync(ext, 2, false);
        }
        let cooler = CDEV.ptr().replace(ptr::null_mut());
        if !cooler.is_null() {
            thermal_cooling_device_unregister(cooler);
        }
        let p = BAT.ptr().replace(ptr::null_mut());
        if !p.is_null() {
            b::sysfs_remove_group(battery_kobj(p), BATTERY.group.ptr());
            power_supply_put(p);
        }
        let adapter = ADAPTER.ptr().replace(ptr::null_mut());
        if !adapter.is_null() {
            b::device_unregister(adapter);
        }
        let class = CLASS.ptr().replace(ptr::null_mut());
        if !class.is_null() {
            b::class_destroy(class);
        }
        for slot in [&AC, &USB] {
            let p = slot.ptr().replace(ptr::null_mut());
            if !p.is_null() {
                power_supply_unregister(p);
            }
        }
    }
}
