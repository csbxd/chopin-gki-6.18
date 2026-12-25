# Chopin Handset A/B Slot Control Module

Uses the Rust `chopin-handset` binary (`crates/chopin-handset`) to inspect and update the standard Android A/B `bootloader_control` (`BCAB` v1.2, IEEE CRC-32) record at offset 2048 of `/dev/block/by-name/misc`.

Supported commands:
- `chopin-handset status`
- `chopin-handset try-slot-a [--tries N]`
- `chopin-handset set-active <a|b> [--tries N]`
- `chopin-handset mark-successful [--slot <a|b>]`

Zero hardcoded SDK, device-model, 12-partition SHA-256, or forced-reboot watchdog restrictions.
