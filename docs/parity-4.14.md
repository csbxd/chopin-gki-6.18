# Stock 4.14 Behavior Parity & Anti-Defensive-Code Ledger

Every first-party Rust driver, out-of-tree SoC driver, and userspace tool in v2 is audited against stock chopin Linux 4.14.186 (`/home/bxd/chopin-ksu.dKxJYJ/kernel`). Any restriction tighter than stock 4.14 is explicitly prohibited.

| Subsystem | Legacy 6.18 Defensive Restriction (Removed in v2) | Stock 4.14 / v2 Aligned Behavior |
|---|---|---|
| **Flashlight / Torch** (`chopin_pmu`) | Hardcoded `uid == 1047 || uid == 1000` check; blocked torch when `temp <= 0°C` or `capacity <= 5%` | Standard VFS/SELinux permissions on `/dev/flashlight` & LED sysfs; no artificial cold-weather or low-SOC lockout |
| **Camera / AF / MDP** (`chopin_cam_*`) | Hardcoded `camera_uid()` / `mdp_media_uid()` / `CAP_SYS_ADMIN` checks in ioctl/open paths | Standard Linux VFS/SELinux device node permissions matching 4.14 ISP/MDP/AF drivers |
| **SPI Controller** (`spi-mt65xx`) | Artificial `xfer->len > 132` FIFO-only cap | Full PIO + DMA transfer lengths without artificial 132-byte limit |
| **USB T-PHY** (`phy-mtk-tphy`) | Hardcoded `res.start != 0x11e40000` rejection | Honor DT `reg` resource directly when `mediatek,force-session-valid` is present |
| **OP-TEE / MiTEE** (`optee`) | Hardcoded `model == "MT6891Z/CZA"` and `resource_size == SZ_4M` locks | Honor DT compatible (`xiaomi,chopin-mitee`) and `mediatek,tee-shm` reserved-memory bounds |
| **MiTEE RPMB** (`chopin_rpmb`) | Hardcoded `chopin_is_supplicant()` comm/path check & artificially narrow command gate | Match 4.14 `rpmb-mtk.c` ioctl ABI and standard device permissions |
| **MT6359 Regulators** (`mt6359-regulator`) | `xiaomi,chopin-wlan-rails-only` arbitrary allowlist filtering out valid PMIC rails | Register all MT6359P rails. Board constraints protect the SoC, DRAM and UFS supplies, USB consumers vote VUSB, and MD1 controls RF and SIM rails through firmware. Unused-rail cleanup stays enabled. |
| **67W Fast Charging & PD** (`chopin_pd`, `chopin_pmu`, `chopin_cp`, `chopin_gauge`) | Coupled to 817-line `tcpm.c` GKI hack with extra caps | Self-contained Rust MT6360 TCPC + PD 3.0 / PPS / Xiaomi 67W UVDM engine matching 4.14 JEITA, thermal, aging, and dual-charge-pump tables |
| **Thermal Policy** (`chopin_thermal`, `chopin_cpufreq`) | Legacy lab 84°C / battery 43°C forced reboot & test freq caps | Pure stock 4.14 `thermal_message` + LVTS hardware trips + Android ThermalHAL; zero kernel-initiated forced reboots |
| **Deep Sleep / LPM** (`chopin_lpm`) | Dead WFI-only `cpuidle_register` fallback & `chopin-lab` wake lock | PSCI `arm,idle-state` + SPM/DCM/SRCLKEN matching 4.14 deep sleep |
| **A/B Boot / Handset / Packer** (`chopin-handset`, `chopin-bootimg`) | Hardcoded `MT6891Z/CZA`, `8 GiB` RAM, `pstore == 0x48090000`, 12-partition SHA256 jail, `SDK == 37`, read-only `misc` | Structural & CRC32 integrity checks only; native Android A/B, OTA, and Recovery compatible |
