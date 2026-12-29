# Chopin GKI 6.18 (v2 — Rust + Pure GKI DDK Architecture)

Pure Android 17 GKI (`android17-6.18-lts`, 6.18.67) + out-of-tree Kleaf DDK driver stack and Rust tooling workspace for Xiaomi Redmi Note 10 Pro 5G / POCO X3 GT (`chopin`, MT6891/MT6893).

## Design Principles

1. **Pure GKI Core (`gki/`)**: Zero board/MTK drivers or board patches inside `vmlinux` / `common/`. Tailored strictly for **KVM**, **DroidSpaces**, and official **KernelSU** (`tiann/KernelSU`), preserving all 10,049 official ARM64 GKI KMI symbols bit-for-bit.
2. **Strict Out-of-Tree DDK Driver Graph (`drivers/`)**: 68 loadable modules (`28` first-party Rust + `24` upstream SoC DDK + `16` decoupled vendor DDK) forming a strict acyclic DAG over GKI KMI only — **0 non-KMI `vmlinux` C imports**, **0 `__symbol_get`/`__symbol_put`**, **0 duplicate exports**, **0 cycles**.
3. **100% Rust for First-Party Code**: Every first-party driver (`drivers/rust/`) and host/on-device tool (`crates/`) is implemented in Rust.
4. **Stock 4.14 Behavior Parity & Zero Defensive Restrictions**: Aligned against stock chopin 4.14 without artificial UID/model/RAM/temperature/SOC/SDK lockouts.

## Repository Layout

| Layer | Path | Contents |
|---|---|---|
| **1. Pure GKI Core** | [`gki/`](gki/) | Pinned `android17-6.18-lts` manifest, `kvm`/`droidspaces`/`ksu`/`gki_common` config fragments, 5 generic GKI patches, KernelSU pin |
| **2a. First-Party Rust Drivers** | [`drivers/rust/`](drivers/rust/) | BTF/kCFI-verified GKI KMI layer (`kmi/`), Tier-0 core bus & vendor hooks (`chopin_bus`, `chopin_irq`, `chopin_rpmb`), Tier-1 platform (9), Tier-2 67W power/PD/TCPC (4), Tier-3 input/peripherals/SCP (9), Tier-4 camera (3) |
| **2b. Upstream SoC DDK** | [`drivers/soc/`](drivers/soc/) | 24 upstream Linux 6.18 out-of-tree DDK modules (`cfg80211`, MTK clocks, pinctrl, PMIC/MT6359, UFS, USB/MTU3, SPI, I2C, LVTS, IOMMU/SMI, TEE/OP-TEE/MiTEE) |
| **2c. Vendor DDK** | [`drivers/vendor/`](drivers/vendor/) | 16 decoupled vendor modules (`mtk_cmdq` split out of `chopin_vcodec`, `chopin_drm`, `chopin_vcodec`, `chopin_mali`, `chopin_audio`, `chopin_modem`, `chopin_apusys`, 9 connectivity modules) |
| **3. Device Tree Overlays** | [`dts/`](dts/) | 8 modular hardware overlays (`01-core.dtso` .. `08-conn.dtso`) |
| **4. Android Userspace** | [`android/`](android/) | [PixelOS 17 CPU scheduling and HWUI](android/mt6893-common/README.md), Android 17 `frameworks/av` Codec2 patch + `pool.S` module, Rust `chopin-handset` KSU module, [Recovery guard and policy](android/handset/README.md#recovery-entry) |
| **5. Rust Tooling Workspace** | [`crates/`](crates/) | Pure-Rust zero-dependency Cargo workspace (`chopin-cli`, `chopin-kmi`, `chopin-cpio`, `chopin-bootimg`, `chopin-ccodec-tool`, `chopin-handset`) |
| **Documentation** | [`docs/`](docs/) | [`architecture.md`](docs/architecture.md), [`dependency-tree.md`](docs/dependency-tree.md), [`parity-4.14.md`](docs/parity-4.14.md) |

## Quick Verification

```sh
# 1. Host Rust tooling tests, Clippy (-D warnings), and formatting
cargo test --workspace
cargo clippy --workspace --all-targets -- -D warnings
cargo fmt --all -- --check

# 2. Device tree overlays
for f in dts/*.dtso; do dtc -@ -I dts -O dtb -o /tmp/$(basename "$f" .dtso).dtbo "$f"; done

# 3. Out-of-tree release Kleaf DDK build (from Kleaf workspace with this repo linked at chopin/)
tools/bazel build --config=release --user_kmi_symbol_lists=//chopin/gki:csbxd_kmi \
  --defconfig_fragment=//chopin/gki:gki_defconfig //chopin/drivers:dist

# 4. Pure-Rust KMI & dependency DAG verification
cargo run -p chopin-cli -- depgraph --modules-dir <dist> --symvers <Module.symvers> --kmi-list <abi_symbollist.raw>
```

## Retail boot images

`chopin pack-boot` uses `--cmdline` when supplied, otherwise inherits the
`--base-boot` command line. With neither option it uses
`bootopt=64S3,32N2,64N2 androidboot.serialconsole=0`. Before writing an image,
it checks that line together with `/chosen/bootargs` from the merged DTB.
Distinct `console=` values are allowed. All builds reject duplicates, LK's
`root=/dev/ram` and `loop.max_part=7`, `printk.devkmsg=off`, and overrides of
`slub_debug`, `page_owner` or `kvm-arm.mode`.

The default Cargo feature set is empty. For development, build with
`cargo build -p chopin-cli --features debug-panic` or select another feature
below. Each feature permits the corresponding parameters in either input and
enables a CLI flag. Only passing the flag adds parameters automatically.
`debug-cmdline` enables all four features.

| Cargo feature | `pack-boot` flag | Added kernel parameters |
|---|---|---|
| `debug-panic` | `--debug-panic SEC` (1–600) | `panic=SEC` |
| `debug-kmsg` | `--debug-kmsg` | `printk.devkmsg=on` |
| `bringup-ignore-unused` | `--bringup-ignore-unused` | `pd_ignore_unused clk_ignore_unused regulator_ignore_unused` |
| `bringup-s2idle` | `--bringup-s2idle` | `mem_sleep_default=s2idle` |
