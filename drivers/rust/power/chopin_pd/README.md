# Chopin MT6360 PD

`chopin_pd` uses only GKI imports. The PMU node at `0x34` owns the DT
connector, pinctrl and GPIO25 IRQ. Its client driver must call
`chopin_pd_register(client, set_vbus)` after initializing the charger.
Registration reserves `0x4e`, checks `29cf:6360`, initializes the TCPC and
requests the IRQ. Loading the module alone does not bind a second driver
to `pmu@34`. Remove the old PMU TCPM registration in the consumer.

Add `//chopin/drivers/rust/power/chopin_pd` to the consumer's `deps`.
Rust consumers include `:api.rs` from this package in `srcs` and use
`#[path = "../chopin_pd/api.rs"] mod pd;` alongside `crate::kmi`. C consumers
add `:chopin_pd_headers` to `deps` and include `<linux/chopin_pd.h>`.

* `set_vbus(source, sink)` is synchronous, sleepable, and returns zero or
  negative errno. The PMU owns the charger lock, physical boost programming,
  protection checks and charger/pump shutdown. `(false, false)` stops both
  paths. The provider must be usable during registration and until
  `chopin_pd_unregister()` returns. For reboot call `chopin_pd_shutdown()`
  instead, after quiescing charging. This includes the timed CC detach.
* Drop the charger lock before registration, teardown, PPS writes, refresh,
  revocation and UVDM/extended-capability requests. Only session and snapshot
  reads may be used inside `set_vbus`. Release power-supply references before
  unregister. The connection generation changes on detach, hard reset, bus
  recovery and removal.
* The PMU owns `usb` and the batterysecret `pd_adapter` attributes including
  `request_vdm_cmd` and `usbpd_verifed`. Pass the header and CPU-order VDOs
  to `chopin_tcpm_send_uvdm`; responses include the header. After verification,
  call `chopin_tcpm_request_source_caps(seq, mi_adapter)` with pumps stopped
  on a fixed contract. A fresh fixed Request, Accept and PS_RDY are required
  for the Xiaomi current rating. Authentication policy belongs to the PMU.
* `tcpm-source-psy-<PMU device name>` reports µV and µA. `ONLINE=1` selects
  fixed, `ONLINE=2` activates PPS, `CURRENT_NOW` and `VOLTAGE_NOW` update
  PPS. The driver renews PPS after 9 s, before the 10 s deadline. Active
  PPS and host sourcing hold a wakeup source for timed I/O.
* `/sys/class/typec/port0` reports roles, orientation and partner. ET7480
  receives `TYPEC_MODE_AUDIO` through the connector's `mode-switch`. The
  `typec` supply also emits change notifications (`MODEL_NAME=audio` for
  Ra/Ra). `/sys/class/chopin_pd/pd/` exposes accessory, session and raw PDOs.

## Validation

From the repository root, run `cargo test -p chopin-hw -- pd::`.

From the Kleaf workspace:

```sh
tools/bazel build //chopin/drivers/rust/power/chopin_pd:chopin_pd
```

Hardware validation still
requires a PMU consumer, both plug orientations, OTG and audio accessories,
an ordinary PD/PPS source and a verified Xiaomi adapter. Check detach during
each transaction, hard reset, suspend and reboot with a PD analyzer.
