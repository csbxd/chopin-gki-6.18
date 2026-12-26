// SPDX-License-Identifier: GPL-2.0-only
//! MediaTek PMIC power and home keys, including Chopin MT6359 wake policy.
#![deny(unsafe_op_in_unsafe_fn)]

#[rustfmt::skip]
#[path = "../../kmi/mod.rs"]
mod kmi;
#[path = "../../hw/src/pmic_keys.rs"]
pub mod pmic_keys;

use core::{
    ffi::{c_void, CStr},
    mem, ptr,
};
use kernel::{bindings as b, error, prelude::*};
use kmi::{input, irq, of, platform, regmap};
use pmic_keys::{
    long_press_reset_writes, KeyIrqs, KeyPolicy, KeySlot, PmicVariant, Update, WakeState,
};

module! {
    type: MtkPmicKeys,
    name: "mtk_pmic_keys",
    authors: ["Chopin"],
    description: "MediaTek PMIC power and home keys",
    license: "GPL",
    alias: [
        "of:N*T*Cmediatek,mt6397-keys", "of:N*T*Cmediatek,mt6397-keysC*",
        "of:N*T*Cmediatek,mt6323-keys", "of:N*T*Cmediatek,mt6323-keysC*",
        "of:N*T*Cmediatek,mt6331-keys", "of:N*T*Cmediatek,mt6331-keysC*",
        "of:N*T*Cmediatek,mt6357-keys", "of:N*T*Cmediatek,mt6357-keysC*",
        "of:N*T*Cmediatek,mt6358-keys", "of:N*T*Cmediatek,mt6358-keysC*",
        "of:N*T*Cmediatek,mt6359-keys", "of:N*T*Cmediatek,mt6359-keysC*",
    ],
}

struct MtkPmicKeys;

const NAME: &CStr = c"mtk-pmic-keys";
static DRIVER: platform::PlatformDriver = platform::PlatformDriver::new();

struct Matches([b::of_device_id; 7]);
// SAFETY: the table and all six variant indices are immutable and static.
unsafe impl Sync for Matches {}

const fn entry(compat: &'static CStr, variant: &'static PmicVariant) -> b::of_device_id {
    let mut id = platform::of_match(compat);
    id.data = ptr::from_ref(variant).cast();
    id
}

static MATCHES: Matches = Matches([
    entry(c"mediatek,mt6397-keys", &PmicVariant::Mt6397),
    entry(c"mediatek,mt6323-keys", &PmicVariant::Mt6323),
    entry(c"mediatek,mt6331-keys", &PmicVariant::Mt6331),
    entry(c"mediatek,mt6357-keys", &PmicVariant::Mt6357),
    entry(c"mediatek,mt6358-keys", &PmicVariant::Mt6358),
    entry(c"mediatek,mt6359-keys", &PmicVariant::Mt6359),
    platform::of_match(c""),
]);

// Each IRQ pair shares one immutable devres allocation. The PM callbacks
// have separate storage and never borrow a handler's state mutably.
struct Key {
    map: *mut b::regmap,
    input: *mut input::input_dev,
    variant: PmicVariant,
    slot: KeySlot,
    code: u32,
    irqs: KeyIrqs,
}

unsafe extern "C" fn handler(number: i32, data: *mut c_void) -> b::irqreturn {
    // SAFETY: both IRQs are drained before their Key and input are released.
    let key = unsafe { &*data.cast::<Key>() };
    let reg = key.variant.regs().key(key.slot).deb_reg;
    let mut status = 0;
    // The parent acknowledges the edge after dispatch. Resample TOPSTATUS
    // once on error so a transient read failure need not lose a release.
    let mut read_status = || unsafe { regmap::regmap_read(key.map, reg, &mut status) };
    if read_status() != 0 && read_status() != 0 {
        return b::irqreturn::IRQ_NONE;
    }
    let release = key.irqs.release == Some(number as u32);
    let Some(event) = key.variant.on_key_irq(key.slot, status, release) else {
        return b::irqreturn::IRQ_NONE;
    };
    unsafe {
        input::input_report_key(key.input, key.code, i32::from(event.pressed));
        input::input_sync(key.input);
    }
    b::irqreturn::IRQ_HANDLED
}

unsafe fn update(map: *mut b::regmap, write: Update) -> i32 {
    unsafe {
        regmap::regmap_update_bits_base(
            map,
            write.reg,
            write.mask,
            write.value,
            ptr::null_mut(),
            false,
            false,
        )
    }
}

type ProbeResult<T> = core::result::Result<T, i32>;

unsafe fn named_irq(pdev: *mut b::platform_device, name: &CStr) -> ProbeResult<u32> {
    let n = unsafe { platform::platform_get_irq_byname(pdev, name.as_ptr()) };
    u32::try_from(n).map_err(|_| n)
}

unsafe fn setup_key(
    pdev: *mut b::platform_device,
    map: *mut b::regmap,
    input: *mut input::input_dev,
    variant: PmicVariant,
    slot: KeySlot,
    child: &of::DeviceNode<'_>,
) -> ProbeResult<Option<KeyIrqs>> {
    // mt6397-core names these resources independently of the DT child names.
    let (press_name, release_name) = match slot {
        KeySlot::Power => (c"powerkey", c"powerkey_r"),
        KeySlot::Home => (c"homekey", c"homekey_r"),
    };
    let regs = variant.regs();
    let press = unsafe { named_irq(pdev, press_name)? };
    let release = if regs.key_release_irq {
        let n = unsafe { named_irq(pdev, release_name)? };
        (n > 0).then_some(n)
    } else {
        None
    };
    let irqs = KeyIrqs { press, release };
    let code = child.read_u32(c"linux,keycodes")?;
    // Keep malformed firmware from indexing past the input device key bitmap.
    if code > b::INPUT_DEVICE_ID_KEY_MAX {
        return Err(-(b::EINVAL as i32));
    }
    // SAFETY: this probe owns dev and the allocation until the devres unwind.
    unsafe {
        let dev = &raw mut (*pdev).dev;
        let key = platform::devm_kzalloc(dev, mem::size_of::<Key>(), b::GFP_KERNEL).cast::<Key>();
        if key.is_null() {
            return Err(-(b::ENOMEM as i32));
        }
        key.write(Key {
            map,
            input,
            variant,
            slot,
            code,
            irqs,
        });
        let rc = update(map, regs.key(slot).interrupt_enable());
        if rc < 0 {
            return Err(rc);
        }
        for number in [Some(press), release].into_iter().flatten() {
            let rc = irq::devm_request_threaded_irq(
                dev,
                number,
                None,
                Some(handler),
                (b::IRQF_ONESHOT | b::IRQF_TRIGGER_HIGH) as usize,
                NAME.as_ptr(),
                key.cast(),
            );
            if rc != 0 {
                return Err(rc);
            }
        }
        input::input_set_capability(input, input::EV_KEY, code);
    }
    Ok(child.has_property(c"wakeup-source").then_some(irqs))
}

fn key_policy(node: &of::DeviceNode<'_>) -> KeyPolicy {
    let mut policy = KeyPolicy {
        keep_long_press_reset: node.has_property(c"xiaomi,keep-long-press-reset"),
        press_only_wakeup: node.has_property(c"xiaomi,press-only-wakeup"),
        ..KeyPolicy::default()
    };
    if !policy.keep_long_press_reset {
        if let Ok(sec) = node.read_u32(c"power-off-time-sec") {
            policy.power_off_time_sec = sec;
        }
        if let Ok(mode) = node.read_u32(c"mediatek,long-press-mode") {
            policy.long_press_mode = mode.into();
        }
    }
    policy
}

unsafe fn bind(pdev: *mut b::platform_device) -> ProbeResult<()> {
    // SAFETY: probe holds the device and its ancestors live. OF match data
    // comes only from MATCHES. The static GKI DT outlives the probe.
    unsafe {
        let dev = &raw mut (*pdev).dev;
        let id = of::of_match_device(MATCHES.0.as_ptr(), dev);
        let parent = (*dev).parent;
        if id.is_null() || parent.is_null() || (*dev).of_node.is_null() {
            return Err(-(b::ENODEV as i32));
        }
        let variant = *(*id).data.cast::<PmicVariant>();
        let node = of::DeviceNode::new((*dev).of_node);
        // On Chopin the MFD borrows its wrapper's regmap (mt6397_probe).
        let mut map = regmap::dev_get_regmap(parent, ptr::null());
        if map.is_null() && !(*parent).parent.is_null() {
            map = regmap::dev_get_regmap((*parent).parent, ptr::null());
        }
        if map.is_null() {
            return Err(-(b::ENODEV as i32));
        }
        let wake = platform::devm_kzalloc(dev, mem::size_of::<WakeState>(), b::GFP_KERNEL)
            .cast::<WakeState>();
        if wake.is_null() {
            return Err(-(b::ENOMEM as i32));
        }
        let input = input::devm_input_allocate_device(dev);
        if input.is_null() {
            return Err(-(b::ENOMEM as i32));
        }
        (*input).name = NAME.as_ptr();
        (*input).id = input::input_id {
            bustype: 0x19,
            vendor: 1,
            product: 1,
            version: 1,
        };
        (*input).dev.parent = dev;

        // The C loop visits all children in order, including disabled ones.
        // Bound that same population before programming either interrupt.
        let mut extra = node.next_child(None);
        for _ in 0..2 {
            extra = extra.and_then(|current| node.next_child(Some(current)));
        }
        if let Some(extra) = extra {
            of::of_node_put(extra.ptr());
            return Err(-(b::EINVAL as i32));
        }
        let (mut power, mut home) = (None, None);
        let mut child = node.next_child(None);
        for (slot, source) in [(KeySlot::Power, &mut power), (KeySlot::Home, &mut home)] {
            let Some(current) = child else { break };
            *source = setup_key(pdev, map, input, variant, slot, &current)
                .inspect_err(|_| of::of_node_put(current.ptr()))?;
            child = node.next_child(Some(current));
        }
        let rc = input::input_register_device(input);
        if rc != 0 {
            return Err(rc);
        }
        let policy = key_policy(&node);
        if let Some(write) = long_press_reset_writes(variant, policy) {
            // The original reset update is best effort after registration.
            let _ = update(map, write);
        }
        wake.write(WakeState::new(policy, power, home));
        (*dev).driver_data = wake.cast();
    }
    Ok(())
}

unsafe extern "C" fn probe(pdev: *mut b::platform_device) -> i32 {
    match unsafe { bind(pdev) } {
        Ok(()) => 0,
        Err(rc) => rc,
    }
}

fn set_wake(number: u32, on: bool) -> i32 {
    // SAFETY: WakeState only holds IRQs successfully requested by this device.
    unsafe {
        if on {
            irq::enable_irq_wake(number)
        } else {
            irq::disable_irq_wake(number)
        }
    }
}

unsafe extern "C" fn suspend(dev: *mut b::device) -> i32 {
    // SAFETY: device PM and unbind serialize access to the published state.
    unsafe { (*(*dev).driver_data.cast::<WakeState>()).plan_suspend(set_wake) }
}

unsafe extern "C" fn resume(dev: *mut b::device) -> i32 {
    unsafe { (*(*dev).driver_data.cast::<WakeState>()).plan_resume(set_wake) }
}

unsafe extern "C" fn remove(pdev: *mut b::platform_device) {
    // Retry any failed wake disables before devres drops the IRQs.
    unsafe { resume(&raw mut (*pdev).dev) };
}

static PM: b::dev_pm_ops = b::dev_pm_ops {
    suspend: Some(suspend),
    resume: Some(resume),
    freeze: Some(suspend),
    thaw: Some(resume),
    poweroff: Some(suspend),
    restore: Some(resume),
    // SAFETY: unused callback slots and reserved fields are zero.
    ..unsafe { mem::zeroed() }
};

impl kernel::Module for MtkPmicKeys {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            error::to_result(DRIVER.register_pm(
                owner.as_ptr(),
                NAME,
                MATCHES.0.as_ptr(),
                probe,
                Some(remove),
                &PM,
            ))?;
        }
        Ok(Self)
    }
}

impl Drop for MtkPmicKeys {
    fn drop(&mut self) {
        unsafe { DRIVER.unregister() };
    }
}
