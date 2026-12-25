// SPDX-License-Identifier: GPL-2.0-only
//! Linux adapters for MT6893 low-power management and board thermistors.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
#[path = "../../hw/src/lpm.rs"]
pub mod lpm;

use core::{
    ffi::{c_char, CStr},
    mem, ptr,
    sync::atomic::{AtomicPtr, Ordering},
};
use hw_traits::{Delay, HwError, HwResult, Mmio, Smc};
use kernel::{bindings as b, prelude::*};
use kmi::{
    io::MmioRegion,
    of, platform as p,
    sync::{IrqLock, Mutex, Storage},
    thermal as th,
};
use lpm::{AuxAdcNtc, Spm, Stats, NTC_NAMES};

module! {
    type: ChopinLpm,
    name: "chopin_lpm",
    authors: ["Chopin"],
    description: "MT6893 SPM, DCM, MCUPM and AUXADC",
    license: "GPL",
}

struct ChopinLpm;
struct Firmware;
struct Wait;

impl Delay for Wait {
    fn delay_us(&mut self, us: u32) {
        unsafe { b::__udelay(us as _) }
    }
}

impl Mmio for MmioRegion<'_> {
    fn read32(&mut self, off: usize) -> HwResult<u32> {
        MmioRegion::read32(self, off).map_err(HwError::Errno)
    }
    fn write32(&mut self, off: usize, val: u32) -> HwResult {
        MmioRegion::write32(self, off, val).map_err(HwError::Errno)
    }
}

impl Smc for Firmware {
    fn call(&mut self, fid: u32, args: [u64; 7]) -> HwResult<[u64; 4]> {
        let [a, b, c, d, e, f, g] = args.map(|v| v as usize);
        let mut r = b::arm_smccc_res::default();
        // SAFETY: GKI supplies the SMCCC result layout. No optional quirk.
        unsafe { b::__arm_smccc_smc(fid as _, a, b, c, d, e, f, g, &mut r, ptr::null_mut()) };
        Ok([r.a0 as u64, r.a1 as u64, r.a2 as u64, r.a3 as u64])
    }
}

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn of_irq_get(np: *mut b::device_node, index: i32) -> i32;
}

struct Config {
    irqs: u32,
    resources: u32,
    constraints: u32,
    mcupm_sta: u32,
    lpm_smc: u32,
}

// GKI has CONFIG_OF_DYNAMIC=n; parsed DT nodes remain valid without puts.
unsafe fn parse_irqs(node: *mut b::device_node) -> HwResult<u32> {
    let mut entries = [[0; 3]; 64];
    let mut count = 0;
    unsafe {
        for index in 0..i32::MAX {
            let np = of::of_parse_phandle(node, c"irq-remain".as_ptr(), index);
            if np.is_null() || count == entries.len() {
                break;
            }
            let target = of::of_parse_phandle(np, c"target".as_ptr(), 0);
            if target.is_null() {
                continue;
            }
            let cells = b::of_property_count_elems_of_size(np, c"value".as_ptr(), 4);
            for row in 0..cells / 4 {
                let Some(slot) = entries.get_mut(count) else {
                    break;
                };
                let mut values = [0u32; 4];
                if values.iter_mut().enumerate().any(|(col, out)| {
                    b::of_property_read_u32_index(
                        np,
                        c"value".as_ptr(),
                        (row as u32).wrapping_mul(4).wrapping_add(col as u32),
                        out,
                    ) < 0
                }) {
                    break;
                }
                let [set_type, irq, cat, src] = values;
                let Ok(irq) = i32::try_from(irq) else {
                    continue;
                };
                let virq = of_irq_get(target, irq);
                if virq <= 0 {
                    continue;
                }
                let data = b::irq_get_irq_data(virq as u32);
                if data.is_null() {
                    continue;
                }
                if set_type != 0 && !(*data).common.is_null() {
                    let trigger = (*(*data).common).state_use_accessors & 0xf;
                    if trigger != 0 {
                        let _ = b::irq_set_irq_type(virq as u32, trigger);
                    }
                }
                *slot = [(*data).hwirq as u32, cat, src];
                count += 1;
            }
        }
    }
    lpm::irq_remain(&mut Firmware, entries.get(..count).ok_or(HwError::Range)?)?;
    Ok(count as u32)
}

unsafe fn parse_controls(
    node: *mut b::device_node,
    name: &CStr,
    apply: fn(&mut Firmware, u32, u32) -> HwResult,
) -> HwResult<u32> {
    let mut count = 0u32;
    for idx in 0..i32::MAX {
        let np = unsafe { of::of_parse_phandle(node, name.as_ptr(), idx) };
        if np.is_null() {
            break;
        }
        let (mut id, mut val) = (0, 0);
        unsafe {
            if of::of_property_read_u32(np, c"id".as_ptr(), &mut id) < 0
                || of::of_property_read_u32(np, c"value".as_ptr(), &mut val) < 0
            {
                continue;
            }
        }
        apply(&mut Firmware, id, val)?;
        count = count.checked_add(1).ok_or(HwError::Range)?;
    }
    Ok(count)
}

// The platform device owns all mappings. Only the PM core touches sleep;
// sysfs takes a short snapshot lock, never held across a poll or SMC.
type Region = MmioRegion<'static>;
struct State {
    sleep: Spm<Region>,
    snapshot: IrqLock<Stats>,
    config: Config,
    adc: AuxAdcNtc<Region>,
    zones: [*mut th::thermal_zone_device; 6],
}

static LIVE: AtomicPtr<State> = AtomicPtr::new(ptr::null_mut());
static ADC_LOCK: Mutex = Mutex::new();
static MATCHES: p::Matches<2> = p::Matches::new([c"mediatek,mtk-lpm", c""]);
static DRIVER: Storage<b::platform_driver> = Storage::zeroed();
static ATTR: Storage<b::device_attribute> = Storage::zeroed();
static ATTRS: Storage<[*mut b::attribute; 2]> = Storage::zeroed();
static GROUP: Storage<b::attribute_group> = Storage::zeroed();
static GROUPS: Storage<[*const b::attribute_group; 2]> = Storage::zeroed();

unsafe extern "C" fn ntc_temp(zone: *mut th::thermal_zone_device, out: *mut i32) -> i32 {
    // SAFETY: removal clears LIVE under this same lock, then drains callbacks.
    unsafe {
        ADC_LOCK.with(|| {
            let s = LIVE.load(Ordering::Acquire);
            if s.is_null() {
                return -(b::ENODEV as i32);
            }
            let Some(ch) = (*s).zones.iter().position(|&z| z == zone) else {
                return -(b::ENODEV as i32);
            };
            match (*s).adc.read_mc(ch as u8, &mut Wait) {
                Ok(mc) => {
                    *out = mc;
                    0
                }
                Err(e) => e.to_errno(),
            }
        })
    }
}

static NTC_OPS: th::thermal_zone_device_ops = th::thermal_zone_device_ops {
    get_temp: Some(ntc_temp),
    ..unsafe { mem::zeroed() }
};

unsafe extern "C" fn suspend_noirq(dev: *mut b::device) -> i32 {
    let s = unsafe { &mut (*p::dev_get_drvdata(dev).cast::<State>()).sleep };
    if let Err(e) = s.suspend_noirq(&mut Wait) {
        pr_warn!(
            "chopin-lpm: incomplete suspend transition: {}\n",
            e.to_errno()
        );
    }
    kmi::profile::lab_info!(
        "chopin-lpm: suspend_noirq pwr=0x{:x} mdp_off={} plls=0x{:x} gce2={}\n",
        s.pwr,
        s.mdp_isolated() as u32,
        u32::from(s.plls),
        s.gce2 as u32
    );
    // Keep the resume callback paired even for an incomplete MDP shutdown.
    0
}

unsafe extern "C" fn resume_noirq(dev: *mut b::device) -> i32 {
    let s = unsafe { p::dev_get_drvdata(dev).cast::<State>() };
    let (st, mdp) = match unsafe { (*s).sleep.resume_noirq(&mut Wait, &mut Firmware) } {
        Ok(v) => v,
        Err(e) => return e.to_errno(),
    };
    unsafe { IrqLock::with(&raw mut (*s).snapshot, |snapshot| *snapshot = st) };
    kmi::profile::lab_info!(
        "chopin-lpm: [SPM] wake r12=0x{:08x} raw=0x{:08x} dbg=0x{:x}/{:x} dur={} 26m={} \
         req0=0x{:x} req1=0x{:x} req4=0x{:x} src=0x{:x} blk=0x{:x} plls=0x{:x} \
         cg={:x}/{:x}/{:x}/{:x}/{:x}/{:x}/{:x}/{:x}\n",
        st.wake[0],
        st.wake[1],
        st.wake[2],
        st.wake[3],
        st.wake[4],
        st.wake[5],
        st.wake[6],
        st.wake[7],
        st.wake[8],
        st.wake[9],
        st.blk,
        u32::from(st.plls),
        st.cg[0],
        st.cg[1],
        st.cg[2],
        st.cg[3],
        st.cg[4],
        st.cg[5],
        st.cg[6],
        st.cg[7]
    );
    if let Err(e) = mdp {
        pr_err!("chopin-lpm: MDP still isolated: {}\n", e.to_errno());
        return e.to_errno();
    }
    0
}

static PM: b::dev_pm_ops = b::dev_pm_ops {
    suspend_noirq: Some(suspend_noirq),
    resume_noirq: Some(resume_noirq),
    freeze_noirq: Some(suspend_noirq),
    thaw_noirq: Some(resume_noirq),
    poweroff_noirq: Some(suspend_noirq),
    restore_noirq: Some(resume_noirq),
    ..unsafe { mem::zeroed() }
};

unsafe extern "C" fn spm_stats_show(
    dev: *mut b::device,
    _: *mut b::device_attribute,
    buf: *mut c_char,
) -> isize {
    unsafe {
        let s = p::dev_get_drvdata(dev).cast::<State>();
        let c = &(*s).config;
        let st = IrqLock::with(&raw mut (*s).snapshot, |snapshot| *snapshot);
        b::sysfs_emit(buf,
            c"irq_remain=%u res_ctrl=%u rc=%u suspends=%llu spm_sleeps=%llu sleep_32k=%llu off26m_32k=%llu r12=0x%08x raw=0x%08x dbg=0x%x/%x dur=%u off26m=%u req0=0x%x req1=0x%x req4=0x%x src=0x%x blk=0x%x cg=%x/%x/%x/%x/%x/%x/%x/%x mcupm_sta=%u lpm_smc=0x%x\n".as_ptr(),
            c.irqs,c.resources,c.constraints,st.suspends,st.sleeps,st.sleep_32k,st.off26m_32k,
            st.wake[0],st.wake[1],st.wake[2],st.wake[3],st.wake[4],st.wake[5],
            st.wake[6],st.wake[7],st.wake[8],st.wake[9],st.blk,
            st.cg[0],st.cg[1],st.cg[2],st.cg[3],st.cg[4],st.cg[5],st.cg[6],st.cg[7],
            c.mcupm_sta,c.lpm_smc
        ) as isize
    }
}

unsafe fn unregister(s: *mut State) {
    unsafe {
        ADC_LOCK.with(|| LIVE.store(ptr::null_mut(), Ordering::Release));
        for &zone in &(*s).zones {
            if !zone.is_null() {
                th::thermal_zone_device_unregister(zone);
            }
        }
    }
}

unsafe fn bind(pd: *mut b::platform_device) -> HwResult {
    // SAFETY: probe owns the device and mappings until removal. The second
    // INFRA view only accesses the disjoint W1S/W1C ADC gates under ADC_LOCK.
    unsafe {
        let dev = &raw mut (*pd).dev;
        let node = (*dev).of_node;
        if node.is_null() {
            return Err(HwError::NoDev);
        }
        let map = |addr: usize, size: usize| {
            let base = b::devm_ioremap(dev, addr as _, size as _);
            if base.is_null() {
                return Err(HwError::Errno(-(b::ENOMEM as i32)));
            }
            Ok(MmioRegion::new(base, size))
        };
        let s = p::devm_kzalloc(dev, mem::size_of::<State>(), b::GFP_KERNEL).cast::<State>();
        if s.is_null() {
            return Err(HwError::Errno(-(b::ENOMEM as i32)));
        }
        let mut infra = map(0x1000_1000, 0x1000)?;
        let mut emi = [map(0x1021_9000, 0x1000)?, map(0x1021_d000, 0x1000)?];
        let mut mbox = map(0x1031_fec0, 0x40)?;
        let spm = map(0x1000_6000, 0x1000)?;
        let mdp = map(0x1f00_0000, 0x1000)?;
        let apmixed = map(0x1000_c000, 0x1000)?;
        let adc = AuxAdcNtc {
            adc: map(0x1100_1000, 0x1000)?,
            infra: map(0x1000_1000, 0x1000)?,
        };
        let gce = b::of_find_node_opts_by_path(c"/gce_mbox_m@10318000".as_ptr(), ptr::null_mut());
        let managed = !gce.is_null() && b::of_device_is_available(gce);
        let (mcupm_sta, lpm_smc) = lpm::dcm_mcupm(&mut infra, &mut emi, &mut mbox, &mut Firmware)?;
        let config = Config {
            irqs: parse_irqs(node)?,
            resources: parse_controls(node, c"resource-ctrl", lpm::resource)?,
            constraints: parse_controls(node, c"constraints", lpm::constraint)?,
            mcupm_sta,
            lpm_smc,
        };
        s.write(State {
            sleep: Spm::new(spm, infra, mdp, apmixed, managed),
            config,
            snapshot: IrqLock::new(Stats::default()),
            adc,
            zones: [ptr::null_mut(); 6],
        });
        LIVE.compare_exchange(ptr::null_mut(), s, Ordering::AcqRel, Ordering::Acquire)
            .map_err(|_| HwError::Busy)?;
        for (ch, name) in NTC_NAMES.iter().enumerate() {
            let zone = th::thermal_zone_device_register_with_trips(
                name.as_ptr(),
                ptr::null(),
                0,
                s.cast(),
                &NTC_OPS,
                ptr::null(),
                0,
                0,
            );
            if zone.is_null() || b::IS_ERR(zone.cast()) {
                unregister(s);
                return Err(if zone.is_null() {
                    HwError::NoDev
                } else {
                    HwError::Errno(b::PTR_ERR(zone.cast()) as i32)
                });
            }
            ADC_LOCK.with(|| (*s).zones[ch] = zone);
            // enable() can call get_temp synchronously.
            let rc = th::thermal_zone_device_enable(zone);
            if rc < 0 {
                unregister(s);
                return Err(HwError::Errno(rc));
            }
        }
        p::platform_set_drvdata(pd, s.cast());
        let c = &(*s).config;
        pr_info!("chopin-lpm: MT6893 LPM initialized: irq_remain={} res_ctrl={} rc={} gce2_managed={} mcupm_sta={} lpm_smc=0x{:x}\n",
            c.irqs,c.resources,c.constraints,managed as u32,mcupm_sta,lpm_smc);
        Ok(())
    }
}

unsafe extern "C" fn probe(pd: *mut b::platform_device) -> i32 {
    unsafe { bind(pd) }.map_or_else(|e| e.to_errno(), |()| 0)
}

unsafe extern "C" fn remove(pd: *mut b::platform_device) {
    unsafe { unregister(p::platform_get_drvdata(pd).cast()) }
}

impl kernel::Module for ChopinLpm {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        // SAFETY: all tables are static and initialized before driver registration.
        unsafe {
            ADC_LOCK.init(c"chopin_lpm_adc");
            let attr = ATTR.ptr();
            (*attr).attr.name = c"spm_stats".as_ptr();
            (*attr).attr.mode = 0o444;
            (*attr).show = Some(spm_stats_show);
            ATTRS.ptr().write([&raw mut (*attr).attr, ptr::null_mut()]);
            (*GROUP.ptr()).attrs = ATTRS.ptr().cast();
            GROUPS.ptr().write([GROUP.ptr(), ptr::null()]);
            let drv = DRIVER.ptr();
            (*drv).driver.name = c"chopin-lpm".as_ptr();
            (*drv).driver.of_match_table = MATCHES.as_ptr();
            (*drv).driver.pm = &PM;
            (*drv).driver.dev_groups = GROUPS.ptr().cast();
            (*drv).probe = Some(probe);
            (*drv).remove = Some(remove);
            kernel::error::to_result(p::__platform_driver_register(drv, owner.as_ptr()))?;
        }
        Ok(Self)
    }
}

impl Drop for ChopinLpm {
    fn drop(&mut self) {
        unsafe { p::platform_driver_unregister(DRIVER.ptr()) }
    }
}
