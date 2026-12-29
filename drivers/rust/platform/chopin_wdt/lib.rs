// SPDX-License-Identifier: GPL-2.0-only
//! Linux watchdog, restart and platform callbacks for the MT6893 TOP-RGU.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;
#[path = "../../hw/src/wdt.rs"]
pub mod wdt;

use core::{ffi::c_void, mem, ptr};
use hw_traits::{HwError, HwResult, Mmio};
use kernel::{bindings as b, prelude::*};
use kmi::{io::MmioRegion, platform as p, profile, sync::Storage, wdt::*};
use wdt::{MAX_TIMEOUT, MIN_TIMEOUT, REGION_SIZE, Wdt};

profile::select_profile! {
    lab {
        #[path = "../../hw/src/wdt_lab.rs"]
        pub mod wdt_lab;
        #[path = "lab.rs"]
        mod policy;
    }
    release {
        #[path = "release.rs"]
        mod policy;
    }
}

module! {
    type: ChopinWdt,
    name: "chopin_wdt",
    authors: ["Chopin"],
    description: "MediaTek MT6893 TOP-RGU watchdog",
    license: "GPL",
    alias: ["of:N*T*Cmediatek,mt6589-wdt", "of:N*T*Cmediatek,mt6589-wdtC*"],
}

struct ChopinWdt;

// Pinned devres allocation. Linux owns the embedded watchdog while registered.
// Never create a Rust reference spanning the fields Linux updates concurrently.
struct State {
    wdd: watchdog_device,
    expdb_nb: b::notifier_block,
    base: *mut c_void,
    policy: policy::Policy,
}

static MATCHES: p::Matches<2> = p::Matches::new([c"mediatek,mt6589-wdt", c""]);
static DRIVER: Storage<b::platform_driver> = Storage::zeroed();
static OPS: Storage<watchdog_ops> = Storage::zeroed();
static INFO: watchdog_info = watchdog_info {
    options: 0x0080 | 0x0100 | 0x8000, // SETTIMEOUT, MAGICCLOSE, KEEPALIVEPING
    firmware_version: 0,
    identity: {
        let mut name = [0; 32];
        let mut i = 0;
        while i < b"mtk-wdt".len() {
            name[i] = b"mtk-wdt"[i];
            i += 1;
        }
        name
    },
};

impl Mmio for MmioRegion<'_> {
    fn read32(&mut self, off: usize) -> HwResult<u32> {
        MmioRegion::read32(self, off).map_err(HwError::Errno)
    }

    fn write32(&mut self, off: usize, val: u32) -> HwResult {
        MmioRegion::write32(self, off, val).map_err(HwError::Errno)
    }
}

type Controller<'a> = Wdt<MmioRegion<'a>>;

/// # Safety
/// Keep the device bound for `'a` and serialize hardware access. Probe
/// validates the complete register window before publishing the state.
unsafe fn controller<'a>(state: *mut State) -> Controller<'a> {
    Wdt::new(unsafe { MmioRegion::new((*state).base, REGION_SIZE) })
}

fn status(result: HwResult) -> i32 {
    result.map_or_else(|err| err.to_errno(), |()| 0)
}

const SYS_RESTART: usize = 1; // linux/reboot.h
const SYS_HALT: usize = 2;
const SYS_POWER_OFF: usize = 3;
const BLK_OPEN_READ: b::blk_mode_t = 1 << 0;
const BLK_OPEN_WRITE: b::blk_mode_t = 1 << 1;
const REQ_OP_READ: b::blk_opf_t = 0;
const EXPDB_BLOCK_BYTES: u32 = 4096;
const EXPDB_ZERO_SECTORS: u64 = 8; // 8 * 512 B = 4096 B (1 UFS logical block)
const EXPDB_PATHS: [&core::ffi::CStr; 2] = [
    c"/dev/block/by-name/expdb",
    c"/dev/block/platform/11270000.ufshci/by-name/expdb",
];

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn devm_register_reboot_notifier(dev: *mut b::device, nb: *mut b::notifier_block) -> i32;
}

unsafe fn read_expdb_hdr(bdev: *mut b::block_device) -> Option<[u8; wdt::EXPDB_HDR_BYTES]> {
    // SAFETY: Caller holds an open `bdev` reference in sleepable reboot-notifier
    // context. `alloc_pages(GFP_KERNEL, 0)` supplies one 4 KiB page and
    // `bio_alloc_bioset` initializes `bi_iter.bi_sector = 0`.
    unsafe {
        let page = b::alloc_pages(b::GFP_KERNEL, 0);
        if page.is_null() {
            return None;
        }
        let bio = b::bio_alloc_bioset(bdev, 1, REQ_OP_READ, b::GFP_KERNEL, &raw mut b::fs_bio_set);
        if bio.is_null() {
            b::__free_pages(page, 0);
            return None;
        }
        let added = b::bio_add_page(bio, page, EXPDB_BLOCK_BYTES, 0);
        let rc = if added == EXPDB_BLOCK_BYTES as i32 {
            b::submit_bio_wait(bio)
        } else {
            -(b::EIO as i32)
        };
        b::bio_put(bio);
        let hdr = if rc == 0 {
            let mapped = b::kmap_local_page(page);
            let mut buf = [0u8; wdt::EXPDB_HDR_BYTES];
            ptr::copy_nonoverlapping(mapped.cast::<u8>(), buf.as_mut_ptr(), buf.len());
            b::kunmap_local(mapped);
            Some(buf)
        } else {
            None
        };
        b::__free_pages(page, 0);
        hdr
    }
}

unsafe fn clear_expdb_dump() {
    // Best-effort consumption of LK's `0xaee0dead` ipanic header on `expdb`.
    // Without stock userspace `aee_aed`, LK's `kedump_restore_mem()` otherwise
    // copies stale `SYS_RAMCONSOLE_RAW` back over SRAM on every clean reboot.
    // SAFETY: Runs in process context from `reboot_notifier` before
    // `device_shutdown()`; every open block file is closed with `bdev_fput`.
    unsafe {
        for path in EXPDB_PATHS {
            let rfile = b::bdev_file_open_by_path(
                path.as_ptr(),
                BLK_OPEN_READ,
                ptr::null_mut(),
                ptr::null(),
            );
            if b::IS_ERR(rfile.cast()) {
                continue;
            }
            let hdr = read_expdb_hdr(b::file_bdev(rfile));
            b::bdev_fput(rfile);
            if !hdr.is_some_and(|h| wdt::expdb_has_pending_dump(&h)) {
                return;
            }
            let wfile = b::bdev_file_open_by_path(
                path.as_ptr(),
                BLK_OPEN_READ | BLK_OPEN_WRITE,
                ptr::null_mut(),
                ptr::null(),
            );
            if b::IS_ERR(wfile.cast()) {
                pr_warn!(
                    "expdb: open for clear failed ({})\n",
                    b::PTR_ERR(wfile.cast()) as i32
                );
                return;
            }
            let bdev = b::file_bdev(wfile);
            let rc = b::blkdev_issue_zeroout(
                bdev,
                0,
                EXPDB_ZERO_SECTORS,
                b::GFP_KERNEL,
                b::BLKDEV_ZERO_NOUNMAP,
            );
            if rc == 0 {
                b::invalidate_bdev(bdev);
                let _ = b::blkdev_issue_flush(bdev);
                pr_info!("expdb: cleared stale AEE dump header\n");
            } else {
                pr_warn!("expdb: clear failed ({})\n", rc);
            }
            b::bdev_fput(wfile);
            return;
        }
    }
}

unsafe extern "C" fn expdb_reboot_notify(
    _nb: *mut b::notifier_block,
    event: usize,
    _data: *mut c_void,
) -> i32 {
    if matches!(event, SYS_RESTART | SYS_HALT | SYS_POWER_OFF) {
        // SAFETY: `reboot_notifier` executes in sleepable process context before
        // `device_shutdown()`.
        unsafe { clear_expdb_dump() };
    }
    b::NOTIFY_DONE as i32
}

unsafe fn clear_ram_console(dev: *mut b::device) {
    // Best-effort cleanup of LK's latched SRAM ram_console exp_type/fiq_step
    // so subsequent warm reboots report `reboot` instead of `lk_crash`.
    // SAFETY: `of_chosen` is immutable on this static DT; `devm_ioremap` and
    // `devm_iounmap` are KMI symbols scoped to `dev` and balanced here.
    unsafe {
        if b::of_chosen.is_null() {
            return;
        }
        let mut len = 0;
        let prop = b::of_get_property(b::of_chosen, c"ram_console".as_ptr(), &mut len);
        if prop.is_null() || len < wdt::RAM_CONSOLE_PROP_BYTES as i32 {
            return;
        }
        let raw = core::slice::from_raw_parts(prop.cast::<u8>(), len as usize);
        let Some(desc) = wdt::parse_ram_console_prop(raw) else {
            return;
        };
        let base = b::devm_ioremap(dev, desc.addr as _, desc.size as _);
        if base.is_null() {
            return;
        }
        let mut region = MmioRegion::new(base, desc.size);
        if let Ok(Some(exp_type)) = wdt::clear_ram_console_boot_reason(&mut region, desc.size) {
            pr_info!("ram_console: cleared latched exp_type 0x{:x}\n", exp_type);
        }
        b::devm_iounmap(dev, base);
    }
}

// Watchdog core serializes the file operations. Lab also takes a per-device
// IRQ lock against sysfs, the feeder and the noirq PM callbacks.
unsafe extern "C" fn start(wdd: *mut watchdog_device) -> i32 {
    unsafe {
        status(policy::start(
            watchdog_get_drvdata(wdd).cast(),
            (*wdd).timeout,
        ))
    }
}

unsafe extern "C" fn stop(wdd: *mut watchdog_device) -> i32 {
    unsafe { status(policy::stop(watchdog_get_drvdata(wdd).cast())) }
}

unsafe extern "C" fn ping(wdd: *mut watchdog_device) -> i32 {
    unsafe { status(policy::ping(watchdog_get_drvdata(wdd).cast())) }
}

unsafe extern "C" fn set_timeout(wdd: *mut watchdog_device, sec: u32) -> i32 {
    let sec = wdt::timeout(sec);
    unsafe {
        let result = policy::set_timeout(watchdog_get_drvdata(wdd).cast(), sec);
        if result.is_ok() {
            (*wdd).timeout = sec;
        }
        status(result)
    }
}

unsafe extern "C" fn restart(wdd: *mut watchdog_device, _: usize, data: *mut c_void) -> i32 {
    // SAFETY: the atomic restart notifier supplies a nullable C command. At
    // machine restart the other CPUs are stopped; no sleep or lock is needed.
    let cmd = if data.is_null() {
        &[][..]
    } else {
        unsafe { kmi::ffi::c_bytes(data.cast()) }
    };
    let mut w = unsafe { controller(watchdog_get_drvdata(wdd).cast()) };
    if let Err(err) = w.prepare_restart(cmd) {
        return err.to_errno();
    }
    loop {
        if let Err(err) = w.trigger_swrst() {
            return err.to_errno();
        }
        unsafe { b::__udelay(5000) };
    }
}

unsafe extern "C" fn probe(pdev: *mut b::platform_device) -> i32 {
    // SAFETY: platform probe has exclusive access until registration. Reverse
    // devres order unregisters callbacks before freeing state and unmapping.
    unsafe {
        let dev = &raw mut (*pdev).dev;
        let res = p::platform_get_resource(pdev, b::IORESOURCE_MEM, 0);
        if res.is_null()
            || (*res).start & 3 != 0
            || (*res)
                .end
                .checked_sub((*res).start)
                .is_none_or(|last| last < (REGION_SIZE - 1) as _)
        {
            return -(b::EINVAL as i32);
        }
        let base = match kernel::error::from_err_ptr(p::devm_ioremap_resource(dev, res)) {
            Ok(base) => base,
            Err(err) => return err.to_errno(),
        };
        let state = p::devm_kzalloc(dev, mem::size_of::<State>(), b::GFP_KERNEL).cast::<State>();
        if state.is_null() {
            return -(b::ENOMEM as i32);
        }
        (*state).base = base;
        if let Err(err) = controller(state).mark_kernel_stage() {
            return err.to_errno();
        }
        clear_ram_console(dev);
        (*state).expdb_nb = b::notifier_block {
            notifier_call: Some(expdb_reboot_notify),
            ..Default::default()
        };
        let nb_rc = devm_register_reboot_notifier(dev, &raw mut (*state).expdb_nb);
        if nb_rc < 0 {
            pr_warn!("expdb: reboot notifier registration failed ({})\n", nb_rc);
        }
        let rc = policy::probe(state, dev);
        if rc != 0 {
            return rc;
        }
        let wdd = &raw mut (*state).wdd;
        (*wdd).parent = dev;
        (*wdd).info = &INFO;
        (*wdd).ops = OPS.ptr();
        (*wdd).min_timeout = MIN_TIMEOUT;
        (*wdd).max_timeout = MAX_TIMEOUT;
        (*wdd).max_hw_heartbeat_ms = MAX_TIMEOUT * 1000;
        (*wdd).timeout = MAX_TIMEOUT;
        (*wdd).status = STOP_ON_REBOOT | STOP_ON_UNREGISTER | NO_PING_ON_SUSPEND;
        // An invalid DT property leaves the core's default in place.
        watchdog_init_timeout(wdd, 0, dev);
        (*wdd).timeout = wdt::timeout((*wdd).timeout);
        // Program the bootloader handoff before PSCI's 128/129 restart handlers.
        watchdog_set_restart_priority(wdd, 200);
        watchdog_set_drvdata(wdd, state.cast());
        p::platform_set_drvdata(pdev, state.cast());
        devm_watchdog_register_device(dev, wdd)
    }
}

impl kernel::Module for ChopinWdt {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        // SAFETY: initialized once before publication and pinned until exit.
        unsafe {
            OPS.ptr().write(watchdog_ops {
                owner: owner.as_ptr(),
                start: Some(start),
                stop: Some(stop),
                ping: Some(ping),
                set_timeout: Some(set_timeout),
                restart: Some(restart),
                ..mem::zeroed()
            });
            let drv = DRIVER.ptr();
            (*drv).probe = Some(probe);
            (*drv).shutdown = Some(policy::shutdown);
            (*drv).driver.name = c"chopin-wdt".as_ptr();
            (*drv).driver.of_match_table = MATCHES.as_ptr();
            (*drv).driver.pm = &policy::PM;
            policy::setup(drv);
            kernel::error::to_result(p::__platform_driver_register(drv, owner.as_ptr()))?;
        }
        Ok(Self)
    }
}

impl Drop for ChopinWdt {
    fn drop(&mut self) {
        // SAFETY: successful registration; unregister drains all bound devices.
        unsafe {
            p::platform_driver_unregister(DRIVER.ptr());
            policy::teardown();
        }
    }
}
