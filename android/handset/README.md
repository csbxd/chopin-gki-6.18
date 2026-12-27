# Chopin Handset A/B Slot Control Module

Uses the Rust `chopin-handset` binary (`crates/chopin-handset`) to inspect and update the standard Android A/B `bootloader_control` (`BCAB` v1.2, IEEE CRC-32) record at offset 2048 of `/dev/block/by-name/misc`.

Supported commands:
- `chopin-handset status`
- `chopin-handset try-slot-a [--tries N]`
- `chopin-handset set-active <a|b> [--tries N]`
- `chopin-handset mark-successful [--slot <a|b>]`

Zero hardcoded SDK, device-model, 12-partition SHA-256, or forced-reboot watchdog restrictions.

## Recovery entry

Build the static guard on an AArch64 Linux host with the following command.

```sh
cargo rustc --release -p chopin-handset --bin chopin-recovery-guard -- \
  -C target-feature=+crt-static -C panic=abort -C strip=symbols
```

Pass `--recovery-guard target/release/chopin-recovery-guard` to `chopin pack-ramdisk` for both diagnostic and production Chopin images. Keep the normal module list separate from `drivers/modules.recovery`. The latter includes camera and video clock suppliers used by display SMI and IOMMU.

The recovery service runs the guard in its existing SELinux domain and retains its init socket. The guard accepts only a zero-padded `boot-recovery` with an empty payload, `recovery\n`, or `recovery\n--show_text\n` and no additional fields. It clears exactly 2048 bytes, syncs and checks the result before executing PixelOS recovery with `--show_text`. Other requests pass through unchanged to stock recovery. I/O errors cause init to retry the service.

This protects against failures after the guard has run. First-stage module loading and storage discovery precede the service. For an untested image, use a nonpersistent boot path with an empty BCB first.

For the PixelOS 17 recovery ramdisk, put the Android host tools on PATH and run `android/sepolicy/build-recovery-policy.sh RECOVERY_CIL ORIGINAL_POLICY OUTPUT` using the matching Soong recovery CIL and base ramdisk policy. The script reproduces the original binary first and checks the new policy for neverallow violations and permissive domains. Add `--recovery-policy OUTPUT` to the ramdisk command for both builds. This policy belongs only in the combined recovery ramdisk, never in Android's platform or vendor policy.
