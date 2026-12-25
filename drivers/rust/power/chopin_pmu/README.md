# Chopin MT6360 PMU

The `xiaomi,chopin-mt6360-observe` I²C client owns charger and FLED registers
at 0x34. Stock `mt6360_pmu_i2c.c` uses plain SMBus register transfers.
The CRC8 protocol in `mt6360_pmic_i2c.c` and `mt6360_ldo_i2c.c` belongs to
other slave addresses. Sending a CRC byte to the PMU could write the next
register. This driver reads back changed fields.

`chopin_pd` owns the TCPC and GPIO25. PMU registration follows charger
initialization. The worker and batterysecret sysfs serialize transactions
with TX. They drop the hardware mutex before entering PD or writing the
TCPM supply. The synchronous VBUS callback takes only the hardware mutex.
Removal closes the interfaces, drains work and transactions, disables power
paths, drops supply references and unregisters PD. Shutdown uses the PD
provider's timed CC detach.

## Board dependencies

The 4.14 `chopin_user_defconfig` selects `charger_ares`. The calibration
comes from `chopin-mt6891.dtsi`, `charger_ares/mtk_charger.c` and
`ti_ares/pd_policy_manager.c`. The `battery` cooling device and
`charge_control_limit` share one vote. The thermal scene comes from
`chopin_bus`. Batterysecret supplies the authentication verdict after
reading a command 5 reply from the current session. The higher PPS current
requires a subsequent successful fixed-contract capability refresh.

The PMU uses `chopin_cp_enable` and `chopin_cp_get_snapshot` for each pump.
The combined `chopin_cp_control` helper rejects VBAT at 4460 mV, below
K10A's 4480 mV FFC target. PMU checks each active pump's currents, die
temperature, bus voltage and agreement with the gauge. It applies the
helper's 10 mV cutoff margin to the selected 4450 or 4480 mV target.

The board must instantiate `ti,bq27z561` and `ti,bq2597x-slave` on I²C0
and the master at 0x65 on I²C9. The stock `xm,xmusb350-charger` client
at 0x35 is optional for DCP high-voltage compatibility. No clients are
created by scanning. The supplied `02-power.dtso` reserves I²C0 for the
legacy PIO stack; check the effective DT and adapter registration before
hardware testing. Without a valid gauge sample the PMU leaves charging
off. Missing pump clients allow fixed charging. The torch works independently.

The 4.14 `flashlights-mt6360.c` single-flash dual-LED path applies an ioctl
duty to both channels. `led:torch_0/1` stage current and `led:switch_0/1`
switch the selected channel. `torch-light0/1/2` provide direct control.
`flash-light0/1` provide timed strobes. VFS modes and SELinux govern access.

## Verification

From the repository root, run `cargo test -p chopin-hw -- pmu::`.

From the Kleaf root:

```sh
tools/bazel build //chopin/drivers/rust/power/chopin_pmu:chopin_pmu
```

On hardware, verify both LED currents and timeouts, sink/source transitions,
BC1.2, PPS requests and pump current sharing, FFC termination, thermal votes,
unplug during authentication or ramp, and CC detach during reboot.
