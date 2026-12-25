# Chopin v3 Mandatory Hardware-Contract Audit Checklist

Every Wave 1–4 rewrite MUST resolve 100% of applicable P0/P1/P2 findings below and verify them with deterministic host tests in `drivers/rust/hw/` and dual-profile (`lab=false` and `lab=true`) Kleaf DDK builds.

## P0 — Crash / Hang / Corruption Blockers (MUST FIX)

1. **`kmi/gpio.rs`**: `gpiod_set_value` & `gpiod_set_value_cansleep` return `void` (`()`), NOT `i32`. Fix prototypes and all callers (`chopin_cam_sensor` etc.).
2. **`kmi/sync.rs` + `chopin_mfg`**: `chopin_mfg` never called `LOCK.init(...)` (uninitialized `struct mutex` -> crash on first GPU power-on). Add initialization-enforcing safety in `kmi::sync` and ensure every driver initializes all mutexes/locks.
3. **`kmi/wait.rs` + `chopin_scp`**: `chopin_scp` `audio_ioctl(0x80047301)` used zeroed `WaitEntry([0; 5])` without `init_wait_entry()` -> permanent hang + NULL-deref panic in `finish_wait()`. Add a safe `kmi::wait` helper wrapping `init_wait_entry`/`prepare_to_wait_event`/`finish_wait`.
4. **`dts/04-display.dtso` vs `dts/05-media.dtso`**: Numeric order lets `05-media.dtso` overwrite `&cam_m4u`/`&cam_m4u0` `mediatek,larbs` (wiping Display LARB 0/1 and VCodec LARB 4/5/7/8) and disable `vdec_gcon@1602f000`. Fix overlay ordering / consolidate cleanly so Display+VCodec+Camera M4U LARBs and `vdec_gcon` are intact in `combined.dtb`.
5. **`chopin_cam_isp`**: Missing `PM_SUSPEND_PREPARE` (priority 0, before `chopin_disp_clk_pwr.c` priority `-10`) MTCMOS teardown for `ISP`/`ISP2`/`IPE`/`CAM`/`CAM_RAWA/B/C` + `CCU` with active-user guards -> leaves `CAM_MAIN` (`BIT(23)`) ON, blocking `DIS`/`MDP`/`MMPLL`/`TVDPLL` off and s2idle 26 MHz XO off.
6. **`chopin_mfg`**:
   - `fhctl.rs::hop()` NEVER sets `FHCTL_HP_EN` (`ID = 1 << 6`) and `read_khz()` reads stale `APMIXEDSYS C1` instead of `MON`, breaking same-posdiv GPU DVFS (`-EIO`).
   - `stop()` writes `0x68` (`MUX_CLR`, ungating `hf_fmfg_ck`) instead of `0x64` (`MUX_SET`, gating clock) before powering off MFGPLL.
7. **`chopin_aw8697` / `chopin_touch` / `chopin_cam_ccu`**: Migrate ALL private `struct Firmware` definitions (especially `chopin_aw8697` missing `#[repr(C)]`) to BTF-asserted `kmi::firmware::FirmwareGuard`.
8. **`chopin_touch`**:
   - `resume_worker()` never resets `gesture = false` -> DT2W permanently kills multitouch after first screen-off.
   - `resume_worker()` calls `request_firmware()` on every wake instead of reloading from cached `fw_buf`.
   - `bus_display(true)` reads `suspended` unlocked; `bus_display(false)` must `cancel_work_sync(&resume_work)` and release active MT slots (no phantom touches).
   - Add `dev_pm_ops` (`suspend`/`resume`) so DT2W wake IRQs never call `spi_sync()` on a suspended SPI master.
   - In `remove()`, unregister `chopin_bus` touch ops BEFORE `cancel_work_sync`.
9. **`chopin_gauge`**:
   - `bq27z561.rs`: `current = -raw` makes `current < 0` when charging and `current > 0` when discharging, but `smooth_soc()` and `status` had INVERTED sign checks (freezing SOC permanently and reporting `NOT_CHARGING` while charging!). Fix sign consistency across all helpers + add exhaustive host unit tests.
10. **`chopin_lpm`**:
   - Restore `wr(st.infra, INFRA_CG2_SET (0xa4), UNUSED2)` (accidentally removed by Boot #52 patch; `0xa30` is AXIMEM DCM while `0xa4` is unused-clock gate `MODULE_SW_CG_2_SET`, both are required per v1 `chopin-idle.c` & `chopin-cpu.c`).
   - Full modular rewrite (`dcm_mcupm`, `mdp`, `pll`, `auxadc`, `spm`) in `drivers/rust/hw/src/lpm.rs` + thin `lib.rs`, with `lab_info!` gating suspend/resume verbose logs in `release`.

## P1 — Hardware Parity & Functional Bugs (MUST FIX)

1. **`chopin_wdt`**:
   - Raise restart priority above PSCI (e.g., `200`, or register reboot notifier) so `NONRST2` (`recovery`/`bootloader`/`rpmbp`/`BYPASS_PWR_KEY`) is written before PSCI resets via EL3.
   - In `prepare_restart()`: clear stale `(1<<1)|(1<<2)|(1<<3)|(1<<13)` before ORing the requested mode, and do NOT set `NONRST2_BYPASS_PWR_KEY` for `kpoc`/`enter_kpoc`.
2. **`chopin_pmu` / `chopin_pd`**:
   - Add `dev_pm_ops` (`suspend`/`resume`) on the I2C device so a wake-enabled MT6360 PD IRQ never hits a suspended I2C5 controller (disable/defer IRQ while suspended, re-enable and schedule work on resume).
   - Remove duplicate `extern "C"` for `system_freezable_wq`/`mod_delayed_work_on`; use `kmi::work`.
   - Remove unchecked `+48` `power_supply.dev` offset; verify via `kmi::power_supply` `layout!`.
3. **`chopin_cp`**:
   - Remove `|| red` from the fatal shutdown branch (`disable(m); disable(s); return ERANGE;`) so `*reduce = red` actually signals current step-down instead of aborting direct charge.
   - Hold `LOCK` around `sample(p)` in `get_property()`.
4. **`chopin_gauge`**:
   - Fix `mac_read()` 36-byte read (use raw `i2c_transfer` instead of 32B-capped SMBus `read_block()`) so `qmax_mah` reads cleanly instead of `-1`.
   - Protect `LIVE` against `remove()` with `LIFE` mutex.
5. **`chopin_scp`**:
   - Register `chopin_bus` display notifier to update `PANEL` (`scp_panel_state()`) for screen-off sensor batching while awake.
   - Pass `THIS_MODULE` (not `null_mut()`) to `AUDIO.init(...)`.
   - Keep `SCP_TO_SPM_REG` clear on MBOX RX / audio RX / `scp_noirq`.
   - Gate diagnostic sysfs attrs cleanly via `kmi::profile`.
6. **`conninfra` (`drivers/vendor/conn/`)**:
   - Wire `conninfra_dev.c` & `connadp/common/mtk_compat.c` display blank notifier to `chopin_bus_disp_register_notifier` (define `CONFIG_DRM_MEDIATEK=1` or equivalent in `conninfra` `BUILD.bazel`) so `conninfra_core_screen_off()`/`on()` actually executes.
7. **`chopin_st54spi`**:
   - Fix double-negated errnos, `read()` returning `0` instead of byte count, `write()` returning `0` instead of `count`, unzeroed `spi_transfer` fields across ioctls, and leaked 90 KB `devm_kzalloc` vs non-DMA-safe `.bss` `STATE` buffer.
8. **`chopin_cam_ccu`**:
   - Fix `boot.rs` (release `CCU_LOCAL_HOLD` instead of holding ARC in reset), load DDR segments 1 & 2 in `loader.rs`, implement real mailbox input/output payload transfer in `mailbox.rs`/`api.rs`, and load `lib3a.ccu` on demand after `/vendor/firmware` mounts. Try the legacy name `chopin-lib3a.ccu` only on `ENOENT`.
9. **`chopin_cpufreq`**:
   - In `set_cap()`, trigger immediate frequency step-down (or `cpufreq_update_policy()`) if current cluster frequency exceeds the new cap.
   - Snapshot boot `vmd1` / `vrfdig` defaults during `probe()` rather than lazily on first modem call.
10. **`chopin_goodix`**:
   - Add `dev_pm_ops` + `enable_irq_wake` for side-fingerprint wake from `s2idle`.
   - Fix `IO_EXIT` IRQ disable leak and add refcount guard on `IO_CLK_ON`/`IO_CLK_OFF`.
11. **`chopin_aw8697`**:
   - Fix `aw_gain()` to set `gain_pending = true`.
   - Avoid blocking synchronous `request_firmware` in `probe()` (defer or tolerate early boot cleanly).
   - Replace `CallbackLock([usize; 1])` with proper `kmi::sync` spinlock.
12. **`chopin_irtx`**:
   - Bound userspace `count` before `dma_alloc_attrs()` and bound sleep duration (use interruptible sleep or release `LOCK` / cap max burst).
13. **`chopin_et7480`**:
   - In `remove()`, call `power_supply_unreg_notifier` BEFORE `cancel_delayed_work_sync`.
14. **C DDK & CLI cleanup**:
   - Guard `"chopin-trial:"` logs in `drivers/soc/tee/optee/call.c` with `#ifdef CHOPIN_LAB` + `local_defines = select({"//chopin/drivers/rust:is_lab": ["CHOPIN_LAB=1"], ...})`.
   - Clean duplicate `&{/mt_charger}` overwrite in `dts/02-power.dtso`.
   - Add `--lab` flag to `crates/chopin-cli` (`drivers-build`) forwarding `--//chopin/drivers/rust:lab=true`.
   - Replace unchecked raw byte offsets (`chopin_cam_isp/iova.rs` `+688`, `chopin_cam_isp/isp.rs` `vm_area_struct`) with BTF-asserted `kmi` `layout!` definitions.
