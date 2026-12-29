// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 TOP-RGU. REQ_MODE and REQ_IRQ belong to preloader thermal routing.
#![forbid(unsafe_code)]

use crate::hw_traits::{HwResult, Mmio};

const MODE: usize = 0x00;
const LENGTH: usize = 0x04;
const RELOAD: usize = 0x08;
const STATUS: usize = 0x0c;
const SWRST: usize = 0x14;
const NONRST: usize = 0x20;
const NONRST2: usize = 0x24;

/// Minimum resource size through the last word this controller uses.
pub const REGION_SIZE: usize = NONRST2 + 4;
/// Minimum whole-second timeout.
pub const MIN_TIMEOUT: u32 = 1;
/// Largest whole-second interval in the 11-bit, 64 Hz length field.
pub const MAX_TIMEOUT: u32 = 31;

const ENABLE: u32 = 1;
const EXTERNAL_POL_HIGH: u32 = 1 << 1;
const EXTERNAL_RESET: u32 = 1 << 2;
const IRQ_ENABLE: u32 = 1 << 3;
const AUTO_START: u32 = 1 << 4;
const IRQ_LEVEL: u32 = 1 << 5;
const DUAL_ENABLE: u32 = 1 << 6;
const MODE_KEY: u32 = 0x2200_0000;
const LENGTH_KEY: u32 = 0x8;
const RELOAD_KEY: u32 = 0x1971;
const SWRST_KEY: u32 = 0x1209;
const NONRST2_BYPASS_PWR_KEY: u32 = 1 << 13;
const RECOVERY: u32 = 1 << 1;
const LEGACY_BOOTLOADER: u32 = 1 << 2;
const STAGE_MASK: u32 = 7 << 29;
const STAGE_KERNEL: u32 = 3 << 29;
const RPMBP: u32 = 1 << 3;

/// Size in bytes of LK's `/chosen/ram_console` property (four LE `u32` words).
pub const RAM_CONSOLE_PROP_BYTES: usize = 16;
/// Size in bytes of the MediaTek `expdb` `ipanic_header` prefix inspected before clearing.
pub const EXPDB_HDR_BYTES: usize = 8;
const AEE_IPANIC_MAGIC: u32 = 0xaee0_dead;
const AEE_IPANIC_MIN_VERSION: u32 = 0x10;
const RAM_CONSOLE_DEF_SRAM: u32 = 1;
const RAM_CONSOLE_MIN_SIZE: usize = 0x44;
const RAM_CONSOLE_MAX_SIZE: usize = 0x10_000;
const RAM_CONSOLE_SIG: u32 = 0x4347_4244; // "DBGC"
const RAM_CONSOLE_OFF_PL: u32 = 0x40;
const RAM_CONSOLE_EXP_MAGIC: u32 = 0xaeed_ead0;
const RAM_CONSOLE_EXP_TYPE_MAX: u32 = 0x0f;
const RC_HDR_SIG: usize = 0x00;
const RC_HDR_OFF_PL: usize = 0x04;
const RC_HDR_OFF_LLK: usize = 0x14;
const RC_HDR_SZ_LK: usize = 0x18;
const RC_HDR_OFF_LINUX: usize = 0x2c;

/// MediaTek SRAM `ram_console` window parsed from `/chosen/ram_console`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RamConsoleDesc {
    /// Physical base address of the Non-Secure SRAM `ram_console` region.
    pub addr: u64,
    /// Size in bytes of the SRAM `ram_console` window.
    pub size: usize,
}

/// Decode LK's `/chosen/ram_console` property (`[sram_addr, sram_size, def_type, mem_info_off]`).
/// LK writes native little-endian `u32` words rather than big-endian FDT cells.
pub fn parse_ram_console_prop(raw: &[u8]) -> Option<RamConsoleDesc> {
    if raw.len() < RAM_CONSOLE_PROP_BYTES {
        return None;
    }
    let addr = u32::from_le_bytes(raw[0..4].try_into().ok()?);
    let size = u32::from_le_bytes(raw[4..8].try_into().ok()?) as usize;
    let def_type = u32::from_le_bytes(raw[8..12].try_into().ok()?);
    if def_type != RAM_CONSOLE_DEF_SRAM
        || addr == 0
        || addr & 3 != 0
        || !(RAM_CONSOLE_MIN_SIZE..=RAM_CONSOLE_MAX_SIZE).contains(&size)
        || size & 3 != 0
    {
        return None;
    }
    Some(RamConsoleDesc {
        addr: u64::from(addr),
        size,
    })
}

/// Clear a latched MediaTek SRAM `ram_console` abnormal-boot marker once Linux
/// has reached watchdog probe, matching stock `mtk_ram_console` and LK's
/// `ram_console_set_exp_type(0)` / `ram_console_is_abnormal_boot()` invariants.
///
/// Returns `Ok(Some(exp_type))` if a latched `AEE_EXP_TYPE_*` (`1..=15`) was
/// cleared back to `0xaeed_ead0`, or `Ok(None)` if already clean or invalid.
pub fn clear_ram_console_boot_reason<M: Mmio>(io: &mut M, size: usize) -> HwResult<Option<u32>> {
    if size < RAM_CONSOLE_MIN_SIZE || size & 3 != 0 {
        return Ok(None);
    }
    if io.read32(RC_HDR_SIG)? != RAM_CONSOLE_SIG || io.read32(RC_HDR_OFF_PL)? != RAM_CONSOLE_OFF_PL
    {
        return Ok(None);
    }
    let off_llk = io.read32(RC_HDR_OFF_LLK)?;
    let sz_lk = io.read32(RC_HDR_SZ_LK)?;
    let off_linux = io.read32(RC_HDR_OFF_LINUX)?;
    let expected = sz_lk
        .checked_add(0x3f)
        .map(|v| v & !0x3f)
        .and_then(|aligned| off_llk.checked_add(aligned));
    if off_linux == 0 || off_linux & 3 != 0 || expected != Some(off_linux) {
        return Ok(None);
    }
    let linux_off = off_linux as usize;
    if linux_off.checked_add(8).is_none_or(|end| end > size) {
        return Ok(None);
    }

    let fiq_step = io.read32(linux_off)?;
    let exp_raw = io.read32(linux_off + 4)?;
    if fiq_step != 0 {
        io.write32(linux_off, 0)?;
    }
    let exp_type = exp_raw ^ RAM_CONSOLE_EXP_MAGIC;
    if exp_type != 0 && exp_type <= RAM_CONSOLE_EXP_TYPE_MAX {
        io.write32(linux_off + 4, RAM_CONSOLE_EXP_MAGIC)?;
        return Ok(Some(exp_type));
    }
    Ok(None)
}

/// Return `true` when the first 8 bytes of `expdb` carry an unconsumed MediaTek
/// `ipanic_header` (`magic == 0xaee0_dead && version >= 0x10`), matching LK's
/// `kedump_restore_mem()` check that otherwise copies stale `SYS_RAMCONSOLE_RAW`
/// back over SRAM `ram_console` on subsequent normal reboots.
pub fn expdb_has_pending_dump(hdr: &[u8]) -> bool {
    if hdr.len() < EXPDB_HDR_BYTES {
        return false;
    }
    let magic = u32::from_le_bytes([hdr[0], hdr[1], hdr[2], hdr[3]]);
    let version = u32::from_le_bytes([hdr[4], hdr[5], hdr[6], hdr[7]]);
    magic == AEE_IPANIC_MAGIC && version >= AEE_IPANIC_MIN_VERSION
}

/// Bound the watchdog interval before encoding it or reporting it to Linux.
pub fn timeout(sec: u32) -> u32 {
    sec.clamp(MIN_TIMEOUT, MAX_TIMEOUT)
}

/// MT6893 has eight cores. Never count the same acknowledgement twice.
#[derive(Default)]
pub struct Kicker {
    pending: u8,
}

impl Kicker {
    /// Begin a round only after every remaining online CPU checked in.
    pub fn begin(&mut self, online: u8) -> bool {
        self.pending &= online;
        if online == 0 || self.pending != 0 {
            return false;
        }
        self.pending = online;
        true
    }

    /// Only the final CPU is allowed to reload the counter.
    pub fn ack(&mut self, cpu: u8) -> bool {
        let bit = 1u8.checked_shl(cpu.into()).unwrap_or(0);
        if self.pending & bit == 0 {
            return false;
        }
        self.pending &= !bit;
        self.pending == 0
    }

    /// CPUs that have not yet checked in.
    pub fn pending(&self) -> u8 {
        self.pending
    }
}

/// Watchdog and software reset controller on an ordered register window.
pub struct Wdt<M> {
    io: M,
}

impl<M: Mmio> Wdt<M> {
    /// Borrow or own a TOP-RGU mapping without accessing the hardware.
    pub fn new(io: M) -> Self {
        Self { io }
    }

    /// MT6893 4.14 sets 32 seconds, saturated to the 11-bit hardware
    /// maximum. The first timeout raises the AP RGU IRQ, the second resets.
    /// The caller must register the IRQ before arming this mode.
    pub fn start_kicker(&mut self) -> HwResult {
        self.io.write32(LENGTH, (0x7ff << 5) | LENGTH_KEY)?;
        self.ping()?;
        self.arm_bypass_pwr_key()?;
        let mode = self.io.read32(MODE)? & !EXTERNAL_POL_HIGH;
        // On TOP-RGU v2 bit 4 is EXTRA_CNT, not the v1 auto-restart flag.
        self.io.write32(
            MODE,
            mode | MODE_KEY | ENABLE | EXTERNAL_RESET | IRQ_ENABLE | DUAL_ENABLE | AUTO_START,
        )
    }

    /// Select single-stage external reset, with no unhandled bark IRQ.
    pub fn start(&mut self, sec: u32) -> HwResult {
        self.set_timeout(sec)?;
        let mode =
            self.io.read32(MODE)? & !(DUAL_ENABLE | IRQ_ENABLE | IRQ_LEVEL | EXTERNAL_POL_HIGH);
        self.io
            .write32(MODE, mode | EXTERNAL_RESET | ENABLE | MODE_KEY)
    }

    /// Disable counting while preserving other MODE settings.
    pub fn stop(&mut self) -> HwResult {
        let mode = self.io.read32(MODE)?;
        self.io.write32(MODE, (mode & !ENABLE) | MODE_KEY)
    }

    /// Reload the running counter.
    pub fn ping(&mut self) -> HwResult {
        self.io.write32(RELOAD, RELOAD_KEY)
    }

    /// Load 64 ticks per second into LENGTH[15:5] and restart the count.
    pub fn set_timeout(&mut self, sec: u32) -> HwResult {
        self.io.write32(LENGTH, (timeout(sec) << 11) | LENGTH_KEY)?;
        self.ping()
    }

    /// Like MTK WDT v2 probe, distinguish a subsequent kernel reset
    /// from a crash in LK. Leave the previous-stage field untouched.
    pub fn mark_kernel_stage(&mut self) -> HwResult {
        self.io.update32(NONRST2, STAGE_MASK, STAGE_KERNEL)
    }

    /// Tell the preloader to boot again without waiting for the power key.
    pub fn arm_bypass_pwr_key(&mut self) -> HwResult {
        self.io
            .update32(NONRST2, NONRST2_BYPASS_PWR_KEY, NONRST2_BYPASS_PWR_KEY)
    }

    /// Preserve the reset cause and route a Linux restart command (without NUL).
    pub fn prepare_restart(&mut self, cmd: &[u8]) -> HwResult {
        let status = self.io.read32(STATUS)?;
        self.io.write32(NONRST, status)?;
        let mut mode = self.io.read32(MODE)? & !(DUAL_ENABLE | IRQ_ENABLE | ENABLE | AUTO_START);
        let flags = match cmd {
            b"rpmbp" => {
                mode |= AUTO_START;
                RPMBP | NONRST2_BYPASS_PWR_KEY
            }
            b"recovery" => RECOVERY | NONRST2_BYPASS_PWR_KEY,
            // MT6359 RTC carries FAST_BOOT. Like 4.14 arch_reset(), do not
            // set the normal reboot bypass bit on the bootloader path.
            b"bootloader" => {
                mode |= EXTERNAL_RESET;
                0
            }
            b"kpoc" | b"enter_kpoc" => 0,
            _ => {
                mode |= AUTO_START;
                NONRST2_BYPASS_PWR_KEY
            }
        };
        self.io.update32(
            NONRST2,
            RECOVERY | LEGACY_BOOTLOADER | RPMBP | NONRST2_BYPASS_PWR_KEY,
            flags,
        )?;
        self.io.write32(MODE, mode | MODE_KEY)
    }

    /// Issue one keyed reset request. Linux retries until reset takes effect.
    pub fn trigger_swrst(&mut self) -> HwResult {
        self.io.write32(SWRST, SWRST_KEY)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::hw_traits::HwError;
    use crate::mock::{Access::*, MockMmio};

    fn controller() -> Wdt<MockMmio> {
        Wdt::new(MockMmio::default())
    }

    #[test]
    fn stock_dual_mode_uses_all_11_length_bits() {
        let mut w = controller();
        w.io.regs.insert(MODE, 0x402);
        w.start_kicker().unwrap();
        assert_eq!(w.io.regs[&LENGTH], 0xffe8);
        assert_eq!(w.io.regs[&RELOAD], RELOAD_KEY);
        assert_eq!(w.io.regs[&MODE], 0x2200_045d);
        assert_eq!(w.io.regs[&NONRST2], NONRST2_BYPASS_PWR_KEY);
    }

    #[test]
    fn stock_kicker_needs_each_online_cpu_once() {
        for online in 1..=u8::MAX {
            let mut k = Kicker::default();
            assert!(k.begin(online));
            let mut reloads = 0;
            for cpu in 0..8 {
                reloads += u32::from(k.ack(cpu));
                assert!(!k.ack(cpu));
                if k.pending() != 0 {
                    assert!(!k.begin(online));
                }
            }
            assert_eq!(reloads, 1);
            assert!(k.begin(online));
        }
        let mut k = Kicker::default();
        assert!(k.begin(0xff));
        for cpu in 0..6 {
            assert!(!k.ack(cpu));
        }
        assert!(!k.begin(0xff));
        assert_eq!(k.pending(), 0xc0);
        assert!(k.begin(0x3f));
        assert!(!k.ack(7));
    }

    #[test]
    fn start_stop_and_ping_use_exact_keys_and_preserve_unrelated_bits() {
        let mut w = controller();
        w.io.regs.insert(0, 0x46a);
        w.start(31).unwrap();
        w.ping().unwrap();
        w.stop().unwrap();
        assert_eq!(
            w.io.log,
            [
                Write(4, 0xf808),
                Write(8, 0x1971),
                Read(0, Ok(0x46a)),
                Write(0, 0x2200_0405),
                Write(8, 0x1971),
                Read(0, Ok(0x2200_0405)),
                Write(0, 0x2200_0404),
            ]
        );
    }

    #[test]
    fn clamps_before_shifting_and_reloads_after_length() {
        for (sec, length) in [
            (0, 0x808),
            (1, 0x808),
            (15, 0x7808),
            (31, 0xf808),
            (32, 0xf808),
            (u32::MAX, 0xf808),
        ] {
            let mut w = controller();
            w.set_timeout(sec).unwrap();
            assert_eq!(w.io.log, [Write(4, length), Write(8, 0x1971)]);
            w.start(sec).unwrap();
            assert_eq!(w.io.regs[&4], length);
            assert_eq!(w.io.regs[&0], 0x2200_0005);
        }
    }

    #[test]
    fn bootloader_preserves_stage_and_clears_normal_reset_bypass() {
        let mut w = controller();
        w.io.regs.insert(NONRST2, 0x4c00_2004);
        w.mark_kernel_stage().unwrap();
        assert_eq!(w.io.regs[&NONRST2], 0x6c00_2004);
        w.prepare_restart(b"bootloader").unwrap();
        assert_eq!(w.io.regs[&NONRST2], 0x6c00_0000);
        assert_eq!(w.io.regs[&MODE], MODE_KEY | EXTERNAL_RESET);
    }

    #[test]
    fn restart_routes_every_command_and_preserves_reset_cause() {
        for (cmd, flag, auto) in [
            (&b""[..], 0, 0x10),
            (b"unknown", 0, 0x10),
            (b"recovery", 2, 0),
            (b"bootloader", 0, 0),
            (b"rpmbp", 8, 0x10),
            (b"kpoc", 0, 0),
            (b"enter_kpoc", 0, 0),
            (b"kpoc-extra", 0, 0x10),
        ] {
            let mut w = controller();
            let expected = if matches!(cmd, b"bootloader" | b"kpoc" | b"enter_kpoc") {
                0x80
            } else {
                0x2080 | flag
            };
            w.io.regs
                .extend([(0x0c, 0xabcd), (0x24, 0x208e), (0, 0x47f)]);
            w.prepare_restart(cmd).unwrap();
            assert_eq!(
                &w.io.log[..5],
                &[
                    Read(0xc, Ok(0xabcd)),
                    Write(0x20, 0xabcd),
                    Read(0, Ok(0x47f)),
                    Read(0x24, Ok(0x208e)),
                    Write(0x24, expected)
                ]
            );
            assert_eq!(w.io.regs[&0x24], expected);
            assert_eq!(w.io.log.last(), Some(&Write(0, 0x2200_0426 | auto)));
            assert!(!w.io.regs.contains_key(&0x14));
            w.trigger_swrst().unwrap();
            assert_eq!(w.io.log.last(), Some(&Write(0x14, 0x1209)));
        }
    }

    #[test]
    fn preloader_request_routing_is_never_accessed() {
        let mut w = controller();
        w.stop().unwrap();
        w.arm_bypass_pwr_key().unwrap();
        w.start(2).unwrap();
        w.ping().unwrap();
        w.prepare_restart(b"rpmbp").unwrap();
        w.trigger_swrst().unwrap();
        for access in w.io.log {
            let (Read(off, _) | Write(off, _)) = access;
            assert!(!matches!(off, 0x30 | 0x34)); // REQ_MODE, REQ_IRQ
            assert!(off < REGION_SIZE);
        }
    }

    #[test]
    fn failed_status_read_aborts_restart_before_first_write() {
        let mut w = controller();
        w.io.script(STATUS, [Err(HwError::Io)]);
        assert_eq!(w.prepare_restart(b""), Err(HwError::Io));
        assert_eq!(w.io.log, [Read(STATUS, Err(HwError::Io))]);
    }

    fn ram_console_sram(fiq_step: u32, exp_raw: u32) -> MockMmio {
        let mut io = MockMmio::default();
        io.regs.extend([
            (RC_HDR_SIG, RAM_CONSOLE_SIG),
            (RC_HDR_OFF_PL, RAM_CONSOLE_OFF_PL),
            (RC_HDR_OFF_LLK, 0x100),
            (RC_HDR_SZ_LK, 0x40),
            (RC_HDR_OFF_LINUX, 0x140),
            (0x140, fiq_step),
            (0x144, exp_raw),
        ]);
        io
    }

    #[test]
    fn parses_little_endian_chosen_ram_console_property() {
        // Exact 16 bytes observed on chopin `/proc/device-tree/chosen/ram_console`.
        let prop = [
            0x00, 0xd0, 0x11, 0x00, 0x00, 0x08, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xc0, 0x0e,
            0x00, 0x00,
        ];
        assert_eq!(
            parse_ram_console_prop(&prop),
            Some(RamConsoleDesc {
                addr: 0x0011_d000,
                size: 0x800,
            })
        );
        assert_eq!(parse_ram_console_prop(&prop[..15]), None);
        // Non-SRAM def_type (DRAM = 2) is rejected.
        let mut dram = prop;
        dram[8] = 2;
        assert_eq!(parse_ram_console_prop(&dram), None);
        // Unaligned or zero base, or out-of-range size is rejected.
        let mut bad_addr = prop;
        bad_addr[0] = 1;
        assert_eq!(parse_ram_console_prop(&bad_addr), None);
        let mut zero_addr = prop;
        zero_addr[0..4].fill(0);
        assert_eq!(parse_ram_console_prop(&zero_addr), None);
        let mut tiny_size = prop;
        tiny_size[4..8].copy_from_slice(&0x40u32.to_le_bytes());
        assert_eq!(parse_ram_console_prop(&tiny_size), None);
        let mut huge_size = prop;
        huge_size[4..8].copy_from_slice(&0x20_000u32.to_le_bytes());
        assert_eq!(parse_ram_console_prop(&huge_size), None);
    }

    #[test]
    fn clears_latched_lk_crash_and_every_valid_exp_type() {
        for exp_type in 1..=15 {
            let mut io = ram_console_sram(0, RAM_CONSOLE_EXP_MAGIC ^ exp_type);
            assert_eq!(
                clear_ram_console_boot_reason(&mut io, 0x800),
                Ok(Some(exp_type))
            );
            assert_eq!(io.regs[&0x144], RAM_CONSOLE_EXP_MAGIC);
            assert_eq!(io.log.last(), Some(&Write(0x144, RAM_CONSOLE_EXP_MAGIC)));
            assert!(!io.log.iter().any(|a| matches!(a, Write(0x140, _))));
        }
    }

    #[test]
    fn clears_stale_fiq_step_alongside_or_without_exp_type() {
        let mut both = ram_console_sram(0xdead, 0xaeed_ead6);
        assert_eq!(clear_ram_console_boot_reason(&mut both, 0x800), Ok(Some(6)));
        assert_eq!(both.regs[&0x140], 0);
        assert_eq!(both.regs[&0x144], RAM_CONSOLE_EXP_MAGIC);

        let mut fiq_only = ram_console_sram(1, RAM_CONSOLE_EXP_MAGIC);
        assert_eq!(
            clear_ram_console_boot_reason(&mut fiq_only, 0x800),
            Ok(None)
        );
        assert_eq!(fiq_only.regs[&0x140], 0);
        assert_eq!(fiq_only.regs[&0x144], RAM_CONSOLE_EXP_MAGIC);
        assert!(!fiq_only.log.iter().any(|a| matches!(a, Write(0x144, _))));
    }

    #[test]
    fn leaves_clean_zero_and_invalid_ram_console_untouched() {
        for exp_raw in [RAM_CONSOLE_EXP_MAGIC, 0, 0xdead_beef, 0xaeed_eae0] {
            let mut io = ram_console_sram(0, exp_raw);
            assert_eq!(clear_ram_console_boot_reason(&mut io, 0x800), Ok(None));
            assert!(!io.log.iter().any(|a| matches!(a, Write(_, _))));
        }

        // Bad magic, bad off_pl, misaligned/mismatched off_linux, or OOB window.
        for (reg, val, size) in [
            (RC_HDR_SIG, 0x1234_5678, 0x800),
            (RC_HDR_OFF_PL, 0x80, 0x800),
            (RC_HDR_OFF_LINUX, 0x180, 0x800),
            (RC_HDR_OFF_LINUX, 0, 0x800),
            (RC_HDR_OFF_LINUX, 0x140, 0x144),
        ] {
            let mut io = ram_console_sram(1, 0xaeed_ead6);
            io.regs.insert(reg, val);
            assert_eq!(clear_ram_console_boot_reason(&mut io, size), Ok(None));
            assert!(!io.log.iter().any(|a| matches!(a, Write(_, _))));
        }
    }

    #[test]
    fn ram_console_read_error_aborts_before_write() {
        let mut io = ram_console_sram(0, 0xaeed_ead6);
        io.script(0x144, [Err(HwError::Io)]);
        assert_eq!(
            clear_ram_console_boot_reason(&mut io, 0x800),
            Err(HwError::Io)
        );
        assert!(!io.log.iter().any(|a| matches!(a, Write(_, _))));
    }

    #[test]
    fn expdb_pending_dump_matches_lk_kedump_header_gate() {
        let mut valid = [0u8; EXPDB_HDR_BYTES];
        valid[0..4].copy_from_slice(&AEE_IPANIC_MAGIC.to_le_bytes());
        valid[4..8].copy_from_slice(&0x10u32.to_le_bytes());
        assert!(expdb_has_pending_dump(&valid));

        valid[4..8].copy_from_slice(&0x11u32.to_le_bytes());
        assert!(expdb_has_pending_dump(&valid));

        // Version <= 0xf is ignored by LK's kedump_restore_mem().
        valid[4..8].copy_from_slice(&0x0fu32.to_le_bytes());
        assert!(!expdb_has_pending_dump(&valid));

        // Zeroed or non-AEE header, and short slices, are ignored.
        assert!(!expdb_has_pending_dump(&[0u8; EXPDB_HDR_BYTES]));
        assert!(!expdb_has_pending_dump(&valid[..7]));
    }

    #[cfg(feature = "lab")]
    mod lab {
        use super::*;
        use crate::wdt_lab::{Feed, LabGuardState};

        const START: u64 = 1_234_567_890;
        const DEADLINE: u64 = START + 90_000_000_000;

        fn probe() -> (Wdt<MockMmio>, LabGuardState) {
            let mut w = controller();
            let state = LabGuardState::probe(&mut w, START).unwrap();
            (w, state)
        }

        #[test]
        fn probe_and_feeder_honor_absolute_deadline_once() {
            let (mut w, mut s) = probe();
            assert!(s.boot_guard_active());
            assert_eq!(s.suspend_guard_sec(), 0);
            assert_eq!(
                w.io.log,
                [
                    Read(0x24, Ok(0)),
                    Write(0x24, 0x2000),
                    Write(4, 0xf808),
                    Write(8, 0x1971),
                    Read(0, Ok(0)),
                    Write(0, 0x2200_0005),
                ]
            );
            assert_eq!(s.delay_ms(START), Some(10_000));
            for tick in 1..=8 {
                w.io.log.clear();
                assert_eq!(
                    s.feed(&mut w, START + tick * 10_000_000_000),
                    Ok(Feed::After(10_000))
                );
                assert_eq!(w.io.log, [Write(8, 0x1971)]);
            }
            s.set_boot_guard(&mut w, 1, DEADLINE - 1).unwrap();
            assert_eq!(s.delay_ms(DEADLINE - 1), Some(1));
            w.io.log.clear();
            assert_eq!(s.feed(&mut w, DEADLINE), Ok(Feed::Restart));
            assert_eq!(s.feed(&mut w, DEADLINE + 1), Ok(Feed::Idle));
            assert!(w.io.log.is_empty());
        }

        #[test]
        fn disarm_stops_idle_timer_and_stale_work() {
            let (mut w, mut s) = probe();
            assert_eq!(s.set_boot_guard(&mut w, 2, START), Err(HwError::Invalid));
            s.set_boot_guard(&mut w, 0, START).unwrap();
            assert!(!s.boot_guard_active());
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
            w.io.log.clear();
            assert_eq!(s.feed(&mut w, DEADLINE), Ok(Feed::Idle));
            assert_eq!(s.set_boot_guard(&mut w, 1, DEADLINE), Err(HwError::Busy));
            assert!(w.io.log.is_empty());
        }

        #[test]
        fn late_sysfs_write_cannot_outrun_a_delayed_feeder() {
            let (mut w, mut s) = probe();
            assert_eq!(s.set_boot_guard(&mut w, 0, DEADLINE), Err(HwError::Busy));
            assert_eq!(s.feed(&mut w, DEADLINE + 123), Ok(Feed::Restart));
        }

        #[test]
        fn cancelling_a_pending_handoff_stops_the_last_timer() {
            let (mut w, mut s) = probe();
            s.set_suspend_guard(&mut w, MAX_TIMEOUT).unwrap();
            s.set_boot_guard(&mut w, 0, START).unwrap();
            s.set_suspend_guard(&mut w, 0).unwrap();
            assert_eq!(s.delay_ms(START), None);
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
        }

        #[test]
        fn disabled_suspend_stops_and_resume_restores_boot_timer() {
            let (mut w, mut s) = probe();
            s.suspend_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
            assert_eq!(s.feed(&mut w, START), Ok(Feed::Idle));
            s.resume_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&MODE] & ENABLE, 1);
            assert_eq!(w.io.regs[&LENGTH], 0xf808);
            assert_eq!(s.delay_ms(DEADLINE + 1), Some(0));
            assert_eq!(s.feed(&mut w, DEADLINE + 1), Ok(Feed::Restart));
        }

        #[test]
        fn fifteen_second_guard_is_armed_only_at_noirq_and_consumed_once() {
            let (mut w, mut s) = probe();
            s.set_boot_guard(&mut w, 0, START).unwrap();
            assert_eq!(s.set_suspend_guard(&mut w, 32), Err(HwError::Range));
            s.set_suspend_guard(&mut w, 15).unwrap();
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
            w.io.regs.insert(NONRST2, 0x80);
            s.suspend_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&NONRST2], 0x2080);
            assert_eq!(w.io.regs[&LENGTH], 0x7808);
            assert_eq!(w.io.regs[&MODE] & ENABLE, 1);
            s.resume_noirq(&mut w).unwrap();
            assert_eq!(s.suspend_guard_sec(), 0);
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
            s.suspend_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
        }

        #[test]
        fn open_watchdog_survives_disarm_and_noirq_roundtrip() {
            let (mut w, mut s) = probe();
            s.user_timer(&mut w, Some(17)).unwrap();
            s.set_timeout(&mut w, 9).unwrap();
            assert_eq!(w.io.regs[&LENGTH], 0xf808);
            s.set_boot_guard(&mut w, 0, START).unwrap();
            assert_eq!(w.io.regs[&LENGTH], 0x4808);
            s.set_suspend_guard(&mut w, 15).unwrap();
            s.suspend_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&LENGTH], 0x7808);
            s.resume_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&LENGTH], 0x4808);
            assert_eq!(w.io.regs[&MODE] & ENABLE, 1);
            s.user_timer(&mut w, None).unwrap();
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
        }

        #[test]
        fn pending_suspend_handoff_survives_disarm_without_auto_reboot() {
            let (mut w, mut s) = probe();
            s.set_suspend_guard(&mut w, 1).unwrap();
            s.set_boot_guard(&mut w, 0, START).unwrap();
            assert_eq!(s.feed(&mut w, DEADLINE), Ok(Feed::After(10_000)));
            assert_eq!(w.io.regs[&LENGTH], 0xf808);
            s.suspend_noirq(&mut w).unwrap();
            assert_eq!(w.io.regs[&LENGTH], 0x808);
            s.resume_noirq(&mut w).unwrap();
            assert_eq!(s.delay_ms(DEADLINE), None);
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
        }

        #[test]
        fn teardown_blocks_requeue_and_rearm() {
            let (mut w, mut s) = probe();
            s.shutdown(&mut w).unwrap();
            assert_eq!(s.feed(&mut w, START), Ok(Feed::Idle));
            assert_eq!(s.set_boot_guard(&mut w, 1, START), Err(HwError::Busy));
            assert_eq!(w.io.regs[&MODE] & ENABLE, 0);
        }
    }
}
