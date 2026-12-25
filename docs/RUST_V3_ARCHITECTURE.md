# Chopin v3 Rust Kernel Architecture Contract

This document defines the mandatory architectural standard for the complete from-scratch rewrite of all 28 Chopin Rust DDK kernel drivers on pure Android 17 GKI 6.18.67 (`common/` unmodified).

## 1. Rust Type-System Invariants (Make Illegal States Unrepresentable)

The goal of this from-scratch rewrite is **not** to port C line-by-line and patch bugs one by one — it is to use Rust's type system so entire **classes** of kernel driver bugs become **compile errors** or **unrepresentable states**:

1. **Two-Layer Hard Boundary (`#![forbid(unsafe_code)]` Core + `#![deny(unsafe_op_in_unsafe_fn)]` Shell)**:
   - Every driver's hardware logic lives in `drivers/rust/hw/src/<driver>.rs` (`chopin-hw`, `edition = "2021"`, `#![no_std]`, `#![forbid(unsafe_code)]`), operating only on pure traits (`Mmio`, `I2cBus`, `SpiBus`, `Regmap`, `Delay`, `Smc`) and verified by deterministic host mock tests (`cargo test --workspace`).
   - Every Kleaf shell (`drivers/rust/<tier>/<driver>/lib.rs`) enforces `#![deny(unsafe_op_in_unsafe_fn)]` with ZERO `#![allow(unsafe_op_in_unsafe_fn, dead_code, unused_must_use)]` and ZERO raw `.sub()` pointer arithmetic (`kernel::container_of!` only).

2. **Ownership-Bound Locks & Initialization Typestate (`kmi::sync`)**:
   - Data protected by a spinlock or mutex MUST live *inside* the lock (`IrqLock<T>`, `Mutex<T>`), never as a separate global accessed via programmer discipline.
   - Initialization before use is enforced by type/state (`InitMutex` / checked-init `Mutex<T>` returning an error or requiring an init token) so locking an uninitialized `struct mutex` or reading shared fields unlocked is impossible.

3. **Algebraic State Machines (`enum`) Over Boolean Soup & Naked Primitives**:
   - **Modes**: Mutually exclusive hardware modes (e.g., `TouchMode::Active { slots } | GestureWake | DeepSleep | PmSuspended(...)`, `PumpHealth::Nominal | StepDown | Fault(...)`) MUST be Rust `enum`s with state-local payloads — never 4–5 independent `bool` fields or `(i32, *mut bool)` out-params.
   - **Units & Directions**: Signed/directional physical quantities (e.g., `BatteryCurrent::ChargingMa(u32) | DischargingMa(u32) | Idle`) are decoded ONCE at the raw register boundary into typed enums/newtypes so sign-inversion bugs are unrepresentable downstream.
   - **Bounded Domain Newtypes**: Hardware limits (`TimeoutSec`, `VgpuSel`, `OppIndex`, `IrBurst`) validate bounds at construction.

4. **Typed Register Abstractions (`SetClrGate`, `Fence`, `MmioRegion`)**:
   - MTK set/clear clock/mux gates and bus-protect fences MUST be modeled as typed structs (`SetClrGate { set, clr, sta, bit }` with `.gate()`/`.ungate()`, `Fence { set, clr, ack }`), eliminating inverted `SET`/`CLR` register writes.

5. **BTF-Verified ABI & RAII Kernel Resources (`drivers/rust/kmi/`)**:
   - Every C ABI struct lives in `kmi/` with `#[repr(C)]` + compile-time BTF `layout!()` assertions.
   - `kmi::firmware::FirmwareGuard` (RAII `Drop`), `kmi::wait::WaitQueue` (encapsulating `init_wait_entry`/`finish_wait`), and DMA-safe heap-only buffers (never constructible from module `.bss`) eliminate struct-mismatch, uninitialized wait-entry, and `.bss` DMA bugs at compile time.

6. **Type-Separated Workqueues (`kmi::work`)**:
   - `FreezableWork` (`system_freezable_wq`) is the default type; `UnfreezableWork` (`system_percpu_wq`) is a separate opt-in type requiring explicit justification, eliminating suspend-time I2C bus errors by default.

7. **Compile-Time Dual Profile (`release` vs `lab`)**:
   - Bazel `bool_flag(name = "lab")` + `select()` + `kmi::profile::select_profile!` compiles distinct module graphs for `release` (0 bytes of debug/guard code) and `lab` (32 kHz hardware auto-recovery + verbose traces).

## 2. Two-Layer Directory Layout

## 2. Compile-Time `release` vs `lab` Profile

- Defined via Bazel `bool_flag(name = "lab", build_setting_default = False)` in `drivers/rust/BUILD.bazel` (loaded from `@bazel_skylib//rules:common_settings.bzl`) and mirrored by Cargo feature `lab` in `drivers/rust/hw/Cargo.toml`.
- `drivers/rust/kmi/BUILD.bazel` selects `profile_release.rs` vs `profile_lab.rs` at compile time (`--//chopin/drivers/rust:lab=false` vs `true`):
  - **`release` (default)**: `LAB = false`, `lab_info!` expands to empty, zero lab guard symbols/strings compiled into any `.ko`, 100% stock 4.14 runtime behavior, zero defensive runtime crutches.
  - **`lab` (verification builds only)**: `LAB = true`, enables verbose register diagnostics (`lab_info!`) and chip-level 32 kHz TOP-RGU hardware auto-recovery in `chopin_wdt`:
    1. **Early-boot guard (31s)**: `chopin_wdt` (loaded 1st) immediately sets `NONRST2 |= NONRST2_BYPASS_PWR_KEY (1 << 13)` and runs the 31s hardware WDT with a periodic 10s freezable feeder. Any early boot hang auto-resets via 32 kHz TOP-RGU straight back to Slot B.
    2. **Suspend guard (`suspend_guard_sec` sysfs)**: When non-zero before `s2idle`, `suspend_noirq` arms the 32 kHz TOP-RGU for `suspend_guard_sec` (1..=31s) with `NONRST2_BYPASS_PWR_KEY` instead of stopping it; `resume_noirq` immediately disarms `suspend_guard_sec` and restores normal operation. Any `s2idle` hang auto-resets back to Slot B without manual intervention.
    3. **No-ADB boot guard (90s)**: Unless userspace/ADB writes `0` to `boot_guard` sysfs within 90s of probe, triggers a clean `kernel_restart(NULL)` back to Slot B.

## 3. Hard Verification Gates (Every Wave)

1. `cargo test --workspace` AND `cargo test --workspace --features chopin-hw/lab` -> 100% PASS.
2. `cargo clippy --workspace --all-targets -- -D warnings` -> 0 warnings.
3. `cargo fmt --all -- --check` -> 0 diffs.
4. Kleaf DDK build on `cs` for BOTH `--//chopin/drivers/rust:lab=false` AND `--//chopin/drivers/rust:lab=true` -> 0 warnings.
5. ELF/KMI/CRC audit against `all_Module.symvers` & `abi_symbollist.raw` -> 0 unresolved, 0 non-KMI C imports, 0 CRC mismatches, exact vermagic `6.18.67-android17-6-maybe-dirty-4k SMP preempt mod_unload modversions aarch64`.
6. Release `.ko` symbol/string check -> 0 lab-only symbols/strings in `lab=false` output.
7. Zero modifications to `common/` (pure Android 17 GKI 6.18.67).
