# Chopin Tier 0

Expose this checkout as `chopin/` in the Kleaf workspace. From that workspace:

```sh
tools/bazel build //chopin/drivers/rust/core:tier0 \
  //chopin/drivers/rust/tests/chopin_bus_consumer
```

The group contains the bus and both restricted-hook modules. The downstream
consumer is a separate link test; keep it out of production module lists.
The hook modules take permanent module references because Android restricted
hooks have no unregister operation.

## Consumers

* Include `//chopin/drivers/rust/kmi` in `srcs` and import `kmi/mod.rs` by
  relative path. Kleaf compiles a single crate per DDK module. The shared
  source uses the GKI-generated bindings and inline helpers where available.
* Add `//chopin/drivers/rust/core/chopin_bus` to `deps`. Rust clients also
  include `//chopin/drivers/rust/core/chopin_bus:api.rs` in `srcs`; see
  `tests/chopin_bus_consumer`. C clients add `:chopin_bus_headers` from
  the same package to `deps` and include `<linux/chopin_bus.h>`.
* The display chain delivers the caller's event and payload synchronously.
  The dedicated touch and thermal notifications are separate calls. Service
  providers register immutable tables and unregister before freeing state.
  The camera must hold an MDP provider reference until its workqueue and
  CMDQ client have been destroyed. Codec and camera share one transition
  mutex; never reacquire it through another entry point.

Android 17's `scripts/Makefile.build` runs `gendwarfksyms` for C objects but
skips it in `rule_rustc_o_rs`. A Rust `.export_symbol` assembly probe produced
a modpost version-generation warning and a zero CRC. The same Rust function
with its C prototype and `EXPORT_SYMBOL_GPL` in a separate translation unit
produced a nonzero CRC. `exports.c` provides only those annotations.

## Runtime boundaries

* Load `chopin_irq` before consumers set media affinity. The GIC hook can
  change IROUTER on affinity updates. Initial distributor setup, the single
  target flag, and effective-affinity reporting remain under GKI control.
* Load `chopin_rpmb` before UFS initialization when possible. It also checks
  for a previously bound `ufshcd-mtk` controller with an RPMB LUN. Its UFS
  prefix and SCSI argument layout target Android 17 arm64; recheck against
  `vmlinux` BTF on kernel upgrades. Access to `/dev/rpmb0` is controlled by
  device permissions and SELinux. Stock SOTER ioctl 9 provisions an
  **irreversible key**; never use it as a smoke test.
* Check ELF imports against `kernel_aarch64_raw_kmi_symbol_list/abi_symbollist.raw`
  plus the Rust symbols imported by GKI's `rust_binder.ko`. Compare CRCs with
  `kernel_aarch64/vmlinux.symvers` and, for consumers, `chopin_bus_Module.symvers`.
  Inspect `__version_ext_names` and `__version_ext_crcs` as well as
  `modprobe --show-modversions` for long Rust symbol names.
