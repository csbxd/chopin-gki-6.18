# Chopin 6.18 Driver Dependency Tree & GKI KMI Contract

All loadable modules form a strict **Directed Acyclic Graph (DAG)** resting exclusively on the **Layer 1 Pure GKI KMI** (10,049 official ARM64 symbols + GKI built-in Rust runtime symbols).

- **Non-KMI `vmlinux` imports**: `0`
- **`__symbol_get` / `__symbol_put` imports**: `0`
- **Circular dependencies**: `0`
- **Chopin board drivers embedded in `vmlinux`**: `0`

## Tier 0 — Core Event Bus & GKI Vendor Hooks (Rust)

| Module | Language | GKI / Peer Dependencies | Role & Exports |
|---|---|---|---|
| `chopin_bus.ko` | Rust | GKI KMI only | Typed event bus & callback registry: display notifiers (`mi_disp_*`, `chopin_bus_disp_*`), touch gesture/display hooks (`chopin_bus_touch_*`), thermal scene/notify (`chopin_bus_thermal_*`), CPU cluster cap (`chopin_bus_cpu_*`), camera codec prepare (`chopin_bus_cam_*`), shared codec transition mutex (`chopin_bus_codec_transition_mutex`) |
| `chopin_irq.ko` | Rust | GKI KMI (`__tracepoint_android_rvh_gic_v3_set_affinity`) | Enables GICv3 1-of-N (`GICD_IROUTER_SPI_MODE_ANY`) routing for MT6893 display/GCE/Mali/VDEC/VENC SPIs |
| `chopin_rpmb.ko` | Rust | GKI KMI (`__tracepoint_android_rvh_ufs_complete_init`) | Exposes MiTEE `/dev/rpmb0` + `/sys/class/BOOT` + `/sys/class/rpmb_dummy` aligned with 4.14 `rpmb-mtk.c` |

## Tier 1 — SoC Platform Infrastructure (Rust + Out-of-Tree Upstream C)

| Module | Language | Peer Module Dependencies | Role |
|---|---|---|---|
| `chopin-ccf.ko` | C (upstream) | GKI KMI only | MediaTek Common Clock Framework core helpers |
| `clk-mt6893-apmixedsys.ko` | C (upstream) | `chopin-ccf` | Audio/ADSP PLLs |
| `clk-mt6893-topckgen.ko` | C (upstream) | `chopin-ccf` | Audio/ADSP top clock muxes & dividers |
| `clk-mt6893-afe.ko` | C (upstream) | `chopin-ccf` | Audio subsystem gates |
| `chopin_clk.ko` | Rust | GKI KMI only | `infracfg_ao`, `imp_iic_wrap_{c,n,s,e}`, and camera/SMI clock gates |
| `mtk-eint.ko` | C (upstream) | GKI KMI only | MediaTek EINT controller |
| `pinctrl-mt6893.ko` | C (upstream) | `mtk-eint` | MT6893 GPIO & pinmux (corrected 8 register bases) |
| `mtk-pmic-wrap.ko` | C (upstream) | GKI KMI only | PMIC SPI wrapper (atomic poll, firmware-owned attach) |
| `mt6397-core.ko` | C (upstream) | `mtk-pmic-wrap` | MT6359 MFD parent |
| `mt6358-irq.ko` | C (upstream) | `mt6397-core` | MT6359 IRQ domain |
| `mtk-pmic-keys.ko` | C (upstream) | `mt6397-core` | Power key & press-only wake |
| `mt6359-regulator.ko` | C (upstream) | `mt6397-core` | Full MT6359 regulator suite (4.14-aligned) |
| `phy-mtk-ufs.ko` | C (upstream) | GKI KMI only | UFS M-PHY |
| `ufs-mediatek.ko` | C (upstream) | `phy-mtk-ufs` | UFS host controller + 4.14 CPU DMA latency QoS |
| `phy-mtk-tphy.ko` | C (upstream) | GKI KMI only | USB T-PHY (`force-session-valid`) |
| `mtu3.ko` | C (upstream) | `phy-mtk-tphy` | USB3 DRD controller + s2idle clock retention |
| `spi-mt65xx.ko` | C (upstream) | GKI KMI only | SPI controller (unrestricted PIO + DMA) |
| `i2c-mt65xx.ko` | C (upstream) | GKI KMI only | Standard MTK I2C buses (I2C5, I2C7) |
| `chopin_i2c_ap.ko` | Rust | GKI KMI only | AP+CCU dual-channel I2C master (I2C2, I2C4, I2C8, I2C9) |
| `lvts_thermal.ko` | C (upstream) | GKI KMI only | MT6893 17 on-die LVTS thermal zones |
| `mtk-smi.ko` | C (upstream) | `chopin_clk` | SMI common & LARBs (stock MT6893 `SMI_BUS_SEL`) |
| `mtk_iommu.ko` | C (upstream) | `mtk-smi` | M4U0 & M4U1 IOMMU (MT6893 LARB remap) |
| `tee.ko` / `rpmb-core.ko` | C (upstream) | GKI KMI only | Generic TEE & RPMB core |
| `optee.ko` | C (upstream) | `tee` | MiTEE static-pool SMC ABI |
| `mtk_cmdq.ko` | C (vendor split) | GKI KMI only | GCE mailbox & CMDQ packet engine (split out of `chopin_vcodec`) |
| `chopin_wl2866d.ko` | Rust | `chopin_i2c_ap`, `i2c-mt65xx` | Shared WL2866D1/D2 LDOs (display DVDD2 + camera rails) |
| `chopin_rtc.ko` | Rust | `mt6397-core` | MT6359 1968-epoch RTC & one-shot alarm |
| `chopin_wdt.ko` | Rust | GKI KMI only | MT6893 top-RGU watchdog |
| `chopin_cpufreq.ko` | Rust | `chopin_bus`, `mt6397-core` | 3-cluster A55/A78 + CCI DVFS, rails, modem VMD1 restore |
| `chopin_mfg.ko` | Rust | `chopin_cpufreq` | Mali power domains, FHCTL and OPP control with VGPU/VSRAM feedback from the shared PMIF controller |
| `chopin_lpm.ko` | Rust | GKI KMI only | MT6893 SPM/DCM/SRCLKEN/AUXADC NTC + deep sleep |
| `chopin_thermal.ko` | Rust | `chopin_bus` | Xiaomi `thermal_message` & scene cooling |

## Tier 2 — Power & 67W Charging Subsystem (Rust)

| Module | Language | Peer Module Dependencies | Role |
|---|---|---|---|
| `chopin_gauge.ko` | Rust | GKI KMI only | BQ27Z561 fuel gauge, battery auth, charging state API |
| `chopin_cp.ko` | Rust | `chopin_gauge` | BQ2597x dual charge pump (master + slave) |
| `chopin_pd.ko` | Rust | GKI KMI only | MT6360 TCPC (`0x4e`) + PD 3.0 / PPS / Xiaomi 67W UVDM engine |
| `chopin_pmu.ko` | Rust | `chopin_gauge`, `chopin_cp`, `chopin_pd`, `chopin_bus` | MT6360 charger, dual torch/flash, LDO/VFP, K10A 4.14 charging policy |

## Tier 3 — Input, Peripherals & Co-Processors (Rust)

| Module | Language | Peer Module Dependencies | Role |
|---|---|---|---|
| `chopin_touch.ko` | Rust | `chopin_bus` | Novatek NT36672C SPI0 touch, SRAM reload, DT2W/gestures |
| `chopin_keypad.ko` | Rust | GKI KMI only | Volume Up / Down keys |
| `chopin_aw8697.ko` | Rust | GKI KMI only | AW8697 LRA haptics (4.14 tuning) |
| `chopin_goodix.ko` | Rust | `chopin_pmu` | Goodix side fingerprint power/reset/IRQ/SPI1-clk |
| `chopin_st21nfc.ko` | Rust | GKI KMI only | ST21NFC controller on I2C7 |
| `chopin_st54spi.ko` | Rust | GKI KMI only | ST54J eSE SPI5 |
| `chopin_irtx.ko` | Rust | GKI KMI only | PWM IR blaster |
| `chopin_et7480.ko` | Rust | GKI KMI only | ET7480 Type-C analog audio switch |
| `chopin_scp.ko` | Rust | `chopin_bus` | SCP Core0/1 IPC, audio bridge, Elliptic ultrasound, HF sensor hub |

## Tier 4 — Camera Subsystem (Rust)

| Module | Language | Peer Module Dependencies | Role |
|---|---|---|---|
| `chopin_cam_sensor.ko` | Rust | `chopin_wl2866d`, `chopin_i2c_ap` | OV64B40 / OV16A1Q / GC02M1 / IMX355 sensors, EEPROM, DW9800VAF VCM, MCLK |
| `chopin_cam_ccu.ko` | Rust | `mtk_iommu` | CCU firmware loader, boot, HAL & mailbox |
| `chopin_cam_isp.ko` | Rust | `chopin_cam_sensor`, `chopin_cam_ccu`, `mtk_cmdq`, `chopin_bus`, `mtk_iommu` | ISP RAW/CAMSV/DIP/MFB/IPE-RSC/MDP/DMA-heap/IOVA |

## Tier 5 — Vendor Subsystem Drivers (Out-of-Tree C DDK)

| Module | Language | Peer Module Dependencies | Role |
|---|---|---|---|
| `connadp.ko`, `connfem.ko`, `btif_drv.ko` | C (vendor) | GKI KMI only | Connectivity base & BTIF |
| `conninfra.ko` | C (vendor) | `connadp` | Connsys power/reset/EMI infrastructure |
| `wmt_chrdev_wifi.ko` | C (vendor) | `conninfra` | Wi-Fi character device |
| `wlan_drv_gen4m_6893.ko` | C (vendor) | `wmt_chrdev_wifi`, `conninfra`, `connadp`, `connfem`, `cfg80211` | MT6893 Gen4m FullMAC Wi-Fi |
| `bt_drv_6893.ko` | C (vendor) | `conninfra`, `connadp`, `connfem`, `btif_drv`, `bluetooth` | MT6893 Bluetooth |
| `gps_drv_dl_v010.ko` | C (vendor) | `conninfra` | GNSS data link |
| `fmradio_drv_connac2x.ko` | C (vendor) | `conninfra` | MT6635 FM radio |
| `chopin_mali.ko` | C (vendor) | `chopin_mfg` | Arm Mali-G77 r32p1 + GED |
| `chopin_drm.ko` | C (vendor) | `mtk_cmdq`, `chopin_bus`, `chopin_wl2866d`, `mtk_iommu` | Native MT6893 DRM + K10A panel + LM36273 |
| `chopin_vcodec.ko` | C (vendor) | `mtk_cmdq`, `chopin_bus`, `mtk_iommu` | MT6893 VDEC/VENC + DPB reference fix |
| `chopin_audio.ko` | C (vendor) | `chopin_et7480`, `chopin_scp`, `clk-mt6893-*` | Stock MT6893 ASoC + ADSP + CS35L41 + ACCDET |
| `chopin_modem.ko` | C (vendor) | `chopin_cpufreq` | MT6893 CCCI / DPMAIF modem |
| `chopin_apusys.ko` | C (vendor) | GKI KMI only | MT6893 APUSYS NPU |
