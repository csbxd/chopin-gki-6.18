# Chopin GKI 6.18 — First-Principles Architecture (v2)

## Design Principles

1. **Pure GKI Core (`gki/`)**: `vmlinux` is generic Google Android 17 (`android17-6.18-lts`, 6.18.67) enhanced strictly for **KVM**, **DroidSpaces**, and official **KernelSU** (`tiann/KernelSU`). Zero MediaTek/chopin board drivers, zero board configs, and zero board-specific kernel patches are embedded in `vmlinux` or `common/`. All 10,049 official ARM64 GKI KMI symbols and struct layouts are preserved bit-for-bit.
2. **Strict Out-of-Tree DDK Driver Architecture (`drivers/`)**: Inspired by Android GKI DDK (`common-modules`) and Asahi Linux, every SoC, board, and vendor driver compiles out-of-tree as a Kleaf `ddk_module` (or `base_kernel` device module) against GKI KMI only — never modifying `common/drivers/` or `common/bazel/modules_private.bzl`.
3. **100% Rust for All First-Party Code**: Every kernel driver, host build/pack/audit CLI, ELF/KMI analyzer, CPIO/bootimg packer, on-device A/B slot tool, and Codec2 patch tool written and maintained by us is implemented in Rust.
4. **Zero Defensive Restrictions / 1:1 Stock 4.14 Alignment**: No hardcoded device model locks (`MT6891Z/CZA`), no hardcoded 8 GiB RAM / pstore / SDK=37 / 12-partition SHA256 jails, no kernel-enforced UID allowlists, no arbitrary SPI 132-byte caps, no artificial flashlight temperature/SOC blocks, no forced-reboot lab timers, and no thermal/charging limits tighter than stock 4.14.
5. **Zero Historical Lab Baggage**: Removed obsolete bring-up scaffolding (`bootfb`, `chopin-present`, `chopin/graphics`, Mesa/Panfrost/Softpipe hacks, `primary-audio`, `trial.c`, `BakaSU`, `chopin-session` forced-reboot guard, 761 legacy lab JSON dumps, and 138 ad-hoc Python/shell scripts).

## 5-Layer Repository Layout

| Layer | Path | Responsibility | Language |
|---|---|---|---|
| **1. GKI Core** | `gki/` | Pinned `android17-6.18-lts` manifest, orthogonal `kvm`/`droidspaces`/`ksu`/`gki_common` config fragments, 3 generic GKI patches, official KernelSU pin | Config / Bazel |
| **2a. First-Party Drivers** | `drivers/rust/` | All drivers written & maintained by us (`kmi`, `core`, `platform`, `power`, `input`, `camera`) as Kleaf Rust `ddk_module`s | **Rust** |
| **2b. SoC DDK Drivers** | `drivers/soc/` | Upstream Linux 6.18 MediaTek / TEE / RPMB drivers built out-of-tree against GKI KMI | C (upstream) |
| **2c. Vendor DDK Drivers** | `drivers/vendor/` | Out-of-tree MTK/ARM vendor IP (`mtk_cmdq` split out of `vcodec`, `conn`, `mali`, `drm`, `vcodec`, `audio`, `modem`, `apusys`) | C (vendor) |
| **3. Device Tree** | `dts/` | 8 modular hardware overlays (`core`, `power`, `cpu-lpm`, `display`, `media`, `audio`, `input`, `conn`) | DTSO |
| **4. Android Userspace** | `android/` | Android 17 `frameworks/av` Codec2 patch + `pool.S` KSU module, clean Rust `chopin-handset` boot control module | Rust / ASM / Patch |
| **5. Tooling Workspace** | `crates/` | Unified Cargo workspace (`chopin-cli`, `chopin-kmi`, `chopin-cpio`, `chopin-bootimg`, `chopin-handset`, `chopin-ccodec-tool`) | **Rust** |

## Key Decoupling Migrations (Build 250 -> v2)

| Legacy Problem (Build 250) | First-Principles Fix (v2) |
|---|---|
| 14 MTK/board drivers built-in (`=y`) in `vmlinux` via `board.config` | Moved to out-of-tree DDK `.ko` modules (`drivers/soc/` & `drivers/rust/`) |
| 817-line `patches/chopin-tcpm-psy.patch` hacking GKI `tcpm.c` + 6 non-KMI `chopin_tcpm_*` exports | Replaced by standalone Rust `chopin_pd.ko` driving MT6360 TCPC (`0x4e`) + PD 3.0 / PPS / Xiaomi 67W UVDM over GKI KMI |
| `patches/chopin-media-irq.patch` hacking GKI `irq-gic-v3.c` | Replaced by Rust `chopin_irq.ko` using GKI vendor hook `android_rvh_gic_v3_set_affinity` |
| `patches/ufs-mitee.patch` hacking GKI `ufshcd.c` | Replaced by Rust `chopin_rpmb.ko` using GKI vendor hook `android_rvh_ufs_complete_init` |
| 6 modules calling non-KMI `__symbol_get` / `__symbol_put` | Replaced by Tier-0 Rust `chopin_bus.ko` event & callback registry |
| `chopin_drm.ko` and `chopin-camera.ko` depending on `chopin_vcodec.ko` for CMDQ | Split `mtk_cmdq.ko` out into Tier-1 `drivers/vendor/cmdq/` |
| `chopin_drm.ko` calling into `chopin-camera.ko` for WL2866D2 display DVDD2 | Split `chopin_wl2866d.ko` (Rust) into Tier-1 shared regulator |
| `chopin-idle.c` mixing LPM, dead `cpuidle_register`, and `thermal_message` (non-KMI `thermal_zone_device`) | Split into Rust `chopin_lpm.ko` + Rust `chopin_thermal.ko` (pure GKI KMI) |
| 30-header monolithic `chopin-camera.c` with hardcoded UID checks | Split into Rust `chopin_cam_sensor.ko`, `chopin_cam_ccu.ko`, `chopin_cam_isp.ko` (standard VFS/SELinux permissions) |
| `chopin_audio.ko` importing non-KMI `do_exit` | Fixed to clean kthread exit (`kthread_complete_and_exit` / return) |
| 138 Python/bash scripts & C `handset.c` | Replaced by unified Cargo workspace (`crates/chopin-*`) |
