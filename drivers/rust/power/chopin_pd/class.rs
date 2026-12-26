// SPDX-License-Identifier: GPL-2.0-only
//! Linux Type-C/USB role switch, power supplies and read-only PD diagnostics.
use crate::{
    api::chopin_tcpm_pd_info as Info,
    check, checked,
    kmi::{
        self,
        power_supply::*,
        sync::{Mutex, Storage},
        sysfs::ClassDevice,
    },
    pd::*,
    transact, Io,
};
use core::{
    ffi::{c_char, c_void, CStr},
    mem, ptr,
};
use kernel::bindings as b;

// Android 17 arm64 typec.h. First bit of the two C bitfields below is
// orientation_aware / usb_pd respectively. Offsets checked with pahole -F btf.
#[repr(C)]
struct Capability {
    port_type: u32,
    data: u32,
    revision: u16,
    pd_revision: u16,
    svdm: u32,
    prefer: i32,
    accessory: [u32; 3],
    orientation: u8,
    usb: u8,
    no_mode_control: bool,
    fwnode: *mut b::fwnode_handle,
    drvdata: *mut c_void,
    pd: *mut c_void,
    ops: *const c_void,
    reserved: [u64; 2],
}
#[repr(C)]
struct Partner {
    pd: u32,
    accessory: u32,
    id: *mut c_void,
    revision: u16,
    usb: u8,
    attach: *const c_void,
    detach: *const c_void,
}
const _: () = {
    assert!(mem::size_of::<Capability>() == 88);
    assert!(mem::offset_of!(Capability, fwnode) == 40);
    assert!(mem::size_of::<Partner>() == 40);
    assert!(mem::offset_of!(Partner, revision) == 16);
};

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn typec_register_port(parent: *mut b::device, cap: *const Capability) -> *mut c_void;
    fn typec_unregister_port(port: *mut c_void);
    fn typec_register_partner(port: *mut c_void, desc: *mut Partner) -> *mut c_void;
    fn typec_unregister_partner(partner: *mut c_void);
    fn typec_set_orientation(port: *mut c_void, orientation: u32) -> i32;
    fn typec_set_mode(port: *mut c_void, mode: i32) -> i32;
    fn typec_set_data_role(port: *mut c_void, role: u32);
    fn typec_set_pwr_role(port: *mut c_void, role: u32);
    fn typec_set_vconn_role(port: *mut c_void, role: u32);
    fn typec_set_pwr_opmode(port: *mut c_void, mode: u32);
    fn fwnode_usb_role_switch_get(node: *mut b::fwnode_handle) -> *mut c_void;
    fn usb_role_switch_set_role(sw: *mut c_void, role: u32) -> i32;
    fn usb_role_switch_put(sw: *mut c_void);
    fn power_supply_register(
        parent: *mut b::device,
        desc: *const power_supply_desc,
        cfg: *const power_supply_config,
    ) -> *mut power_supply;
    fn power_supply_unregister(psy: *mut power_supply);
    fn of_find_node_opts_by_path(
        path: *const c_char,
        opts: *mut *const c_char,
    ) -> *mut b::device_node;
    fn scnprintf(buf: *mut c_char, size: usize, fmt: *const c_char, ...) -> i32;
    fn sysfs_emit(buf: *mut c_char, fmt: *const c_char, ...) -> i32;
}

static CAP: Storage<Capability> = Storage::zeroed();
static NAME: Storage<[c_char; 64]> = Storage::zeroed();
static PD: Storage<power_supply_desc> = Storage::zeroed();
static TYPEC: Storage<power_supply_desc> = Storage::zeroed();
static SYS: ClassDevice<4> = ClassDevice::new();
static VIEW_LOCK: Mutex = Mutex::new();
static VIEW: Storage<View> = Storage::zeroed();

#[derive(Default, Copy, Clone, PartialEq, Eq)]
pub(crate) struct View {
    pub(crate) valid: bool,
    pub(crate) info: Info,
    pub(crate) cc: Cc,
    pub(crate) contract: Contract,
    pub(crate) host: bool,
    pub(crate) pps: bool,
    pub(crate) vbus: bool,
    pub(crate) rev: u16,
}

pub(crate) unsafe fn init() {
    unsafe {
        VIEW_LOCK.init(c"chopin_pd_snapshot");
        VIEW.ptr().write(View::default());
    }
}
pub(crate) fn view() -> View {
    unsafe { VIEW_LOCK.with(|| *VIEW.ptr()) }
}
pub(crate) fn invalidate() {
    unsafe { VIEW_LOCK.with(|| VIEW.ptr().write(View::default())) }
}

impl View {
    fn label(self) -> &'static CStr {
        match self.cc.role {
            Role::Audio => c"audio",
            Role::Debug => c"debug",
            Role::Sink => c"sink",
            Role::Source => c"source",
            Role::Open => c"none",
        }
    }
    fn orientation(self) -> u32 {
        if !self.info.attached {
            0
        } else if self.cc.reverse {
            2
        } else {
            1
        }
    }
    fn mode(self) -> u32 {
        if self.contract.position != 0 {
            3
        } else if self.cc.role == Role::Source || self.cc.ma == 1500 {
            1
        } else if self.cc.ma == 3000 {
            2
        } else {
            0
        }
    }
    fn usb_role(self) -> u32 {
        if !matches!(self.cc.role, Role::Sink | Role::Source) || !self.vbus {
            0
        } else if self.host {
            1
        } else {
            2
        }
    }
}

static PROPS: [power_supply_property; 9] = [
    POWER_SUPPLY_PROP_PRESENT,
    POWER_SUPPLY_PROP_ONLINE,
    POWER_SUPPLY_PROP_USB_TYPE,
    POWER_SUPPLY_PROP_VOLTAGE_MIN,
    POWER_SUPPLY_PROP_VOLTAGE_MAX,
    POWER_SUPPLY_PROP_VOLTAGE_NOW,
    POWER_SUPPLY_PROP_CURRENT_MAX,
    POWER_SUPPLY_PROP_CURRENT_NOW,
    POWER_SUPPLY_PROP_MODEL_NAME,
];

unsafe extern "C" fn get_property(
    _: *mut power_supply,
    prop: power_supply_property,
    out: *mut power_supply_propval,
) -> i32 {
    let v = view();
    let sink = v.cc.role == Role::Sink && v.vbus;
    let c = if sink {
        v.contract
    } else {
        Contract::default()
    };
    let value = match prop {
        POWER_SUPPLY_PROP_PRESENT => i32::from(v.info.attached),
        POWER_SUPPLY_PROP_ONLINE => {
            if !sink {
                0
            } else if c.pps {
                2
            } else {
                1
            }
        }
        // PMU uses USB_TYPE to detect support even with a fixed contract.
        POWER_SUPPLY_PROP_USB_TYPE => {
            if c.position == 0 {
                5
            } else if v.pps {
                8
            } else {
                6
            }
        }
        POWER_SUPPLY_PROP_VOLTAGE_MIN => (c.lo as i32).saturating_mul(1000),
        POWER_SUPPLY_PROP_VOLTAGE_MAX => (c.hi as i32).saturating_mul(1000),
        POWER_SUPPLY_PROP_VOLTAGE_NOW => (c.mv as i32).saturating_mul(1000),
        POWER_SUPPLY_PROP_CURRENT_MAX => (c.limit as i32).saturating_mul(1000),
        POWER_SUPPLY_PROP_CURRENT_NOW => (c.ma as i32).saturating_mul(1000),
        POWER_SUPPLY_PROP_MODEL_NAME => {
            unsafe {
                (*out).strval = v.label().as_ptr();
            }
            return 0;
        }
        _ => return INVALID,
    };
    unsafe {
        (*out).intval = value;
    }
    0
}
unsafe extern "C" fn writable(_: *mut power_supply, prop: power_supply_property) -> i32 {
    i32::from(matches!(
        prop,
        POWER_SUPPLY_PROP_ONLINE | POWER_SUPPLY_PROP_VOLTAGE_NOW | POWER_SUPPLY_PROP_CURRENT_NOW
    ))
}
unsafe extern "C" fn set_property(
    _: *mut power_supply,
    prop: power_supply_property,
    value: *const power_supply_propval,
) -> i32 {
    let Ok(n) = u32::try_from(unsafe { (*value).intval }) else {
        return INVALID;
    };
    let cmd = match prop {
        POWER_SUPPLY_PROP_ONLINE => Command::Online(n),
        POWER_SUPPLY_PROP_VOLTAGE_NOW => Command::Voltage(n / 1000),
        POWER_SUPPLY_PROP_CURRENT_NOW => Command::Current(n / 1000),
        _ => return INVALID,
    };
    transact(cmd, view().info.session_seq).map_or_else(|e| e, |_| 0)
}

unsafe extern "C" fn accessory(
    _: *mut b::device,
    _: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    unsafe { sysfs_emit(buf, c"%s\n".as_ptr(), view().label().as_ptr()) as isize }
}
unsafe extern "C" fn session(
    _: *mut b::device,
    _: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    unsafe { sysfs_emit(buf, c"%u\n".as_ptr(), view().info.session_seq) as isize }
}
unsafe extern "C" fn source_caps(
    _: *mut b::device,
    _: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    let [a, b, c, d, e, f, g] = view().info.source_caps;
    unsafe {
        sysfs_emit(
            buf,
            c"%08x %08x %08x %08x %08x %08x %08x\n".as_ptr(),
            a,
            b,
            c,
            d,
            e,
            f,
            g,
        ) as isize
    }
}

// Preserve the vendor SELinux device paths when the platform nodes exist.
unsafe fn parent<T>(
    path: &CStr,
    fallback: *mut b::device,
    f: impl FnOnce(*mut b::device) -> T,
) -> T {
    unsafe {
        let np = of_find_node_opts_by_path(path.as_ptr(), ptr::null_mut());
        if np.is_null() {
            return f(fallback);
        }
        let pdev = kmi::ffi::of_find_device_by_node(np);
        if pdev.is_null() {
            return f(fallback);
        }
        let dev = &raw mut (*pdev).dev;
        let result = f(dev);
        b::put_device(dev);
        result
    }
}

pub(crate) struct Classes {
    port: *mut c_void,
    partner: *mut c_void,
    switch: *mut c_void,
    pd: *mut power_supply,
    typec: *mut power_supply,
    sys: bool,
}

impl Classes {
    pub(crate) unsafe fn register(dev: *mut b::device, connector: *mut b::device_node) -> Io<Self> {
        unsafe {
            let mut this: Self = mem::zeroed();
            let fwnode = &raw mut (*connector).fwnode;
            this.switch = checked(fwnode_usb_role_switch_get(fwnode))?;
            CAP.ptr().write(Capability {
                port_type: 2,
                data: 2,
                revision: 0x0120,
                pd_revision: 0x0300,
                svdm: 1,
                prefer: 0,
                accessory: [1, 2, 0],
                orientation: 1,
                usb: 3,
                fwnode,
                ..mem::zeroed()
            });
            this.port = checked(parent(c"/rt-pd-manager", dev, |p| {
                typec_register_port(p, CAP.ptr())
            }))?;
            let name = NAME.ptr().cast::<c_char>();
            scnprintf(name, 64, c"tcpm-source-psy-%s".as_ptr(), (*dev).kobj.name);
            for (desc, label) in [
                (PD.ptr(), name.cast_const()),
                (TYPEC.ptr(), c"typec".as_ptr()),
            ] {
                desc.write(power_supply_desc {
                    name: label,
                    type_: POWER_SUPPLY_TYPE_USB,
                    usb_types: (1 << 5) | (1 << 6) | (1 << 8),
                    properties: PROPS.as_ptr(),
                    num_properties: PROPS.len(),
                    get_property: Some(get_property),
                    ..mem::zeroed()
                });
            }
            (*PD.ptr()).set_property = Some(set_property);
            (*PD.ptr()).property_is_writeable = Some(writable);
            let cfg = power_supply_config {
                fwnode,
                ..mem::zeroed()
            };
            // Keep both supplies under the policy-visible battery subtree.
            // A transient missing parent must not leave them on the PMU bus.
            parent(c"/battery", ptr::null_mut(), |p| -> Io<()> {
                if p.is_null() {
                    return Err(-(b::EPROBE_DEFER as i32));
                }
                this.pd = checked(power_supply_register(p, PD.ptr(), &cfg))?;
                this.typec = checked(power_supply_register(p, TYPEC.ptr(), &mem::zeroed()))?;
                Ok(())
            })?;
            SYS.register(
                c"chopin_pd",
                dev,
                c"pd",
                None,
                &[
                    (c"accessory", accessory),
                    (c"session", session),
                    (c"source_caps", source_caps),
                ],
            )?;
            this.sys = true;
            Ok(this)
        }
    }
    pub(crate) fn publish(&mut self, v: View) -> Io {
        let old = view();
        if old == v {
            return Ok(());
        }
        let changed = v.cc.role != old.cc.role || !old.valid;
        let pd = v.contract.position != 0;
        unsafe {
            if changed || old.usb_role() != v.usb_role() {
                check(usb_role_switch_set_role(self.switch, v.usb_role()))?;
            }
            if changed || pd != (old.contract.position != 0) || v.rev != old.rev {
                if !self.partner.is_null() {
                    typec_unregister_partner(self.partner);
                    self.partner = ptr::null_mut();
                }
                if v.info.attached {
                    let mut partner = Partner {
                        pd: u32::from(pd),
                        accessory: match v.cc.role {
                            Role::Audio => 1,
                            Role::Debug => 2,
                            _ => 0,
                        },
                        revision: if !pd {
                            0
                        } else if v.rev == 2 {
                            0x0300
                        } else {
                            0x0200
                        },
                        usb: if v.usb_role() != 0 { 3 } else { 0 },
                        ..mem::zeroed()
                    };
                    self.partner = checked(typec_register_partner(self.port, &mut partner))?;
                }
            }
            if changed {
                check(typec_set_orientation(self.port, v.orientation()))?;
                check(typec_set_mode(
                    self.port,
                    match v.cc.role {
                        Role::Open => 0,
                        Role::Audio => 5,
                        Role::Debug => 6,
                        _ => 1,
                    },
                ))?;
                typec_set_pwr_role(self.port, u32::from(v.cc.role == Role::Source));
                typec_set_vconn_role(self.port, u32::from(v.cc.ra));
            }
            if changed || old.host != v.host {
                typec_set_data_role(self.port, u32::from(v.host));
            }
            if changed || old.mode() != v.mode() {
                typec_set_pwr_opmode(self.port, v.mode());
            }
            VIEW_LOCK.with(|| VIEW.ptr().write(v));
            if changed
                || old.contract != v.contract
                || old.vbus != v.vbus
                || old.pps != v.pps
                || old.info.session_seq != v.info.session_seq
                || old.info.source_caps != v.info.source_caps
            {
                power_supply_changed(self.typec);
                power_supply_changed(self.pd);
            }
        }
        Ok(())
    }
}

impl Drop for Classes {
    fn drop(&mut self) {
        unsafe {
            if self.sys {
                SYS.unregister();
            }
            if !self.typec.is_null() {
                power_supply_unregister(self.typec);
            }
            if !self.pd.is_null() {
                power_supply_unregister(self.pd);
            }
            if !self.partner.is_null() {
                typec_unregister_partner(self.partner);
            }
            if !self.port.is_null() {
                typec_set_mode(self.port, 0);
                typec_set_orientation(self.port, 0);
                typec_unregister_port(self.port);
            }
            if !self.switch.is_null() {
                usb_role_switch_set_role(self.switch, 0);
                usb_role_switch_put(self.switch);
            }
        }
    }
}
