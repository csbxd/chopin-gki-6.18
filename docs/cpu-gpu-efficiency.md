# Chopin CPU and GPU operating points

## Scope and qualification

The CPU frequency table, the two CCI maps and the Mali segment-1 table keep the stock frequency range. The A55 maximum is 2 GHz, both A78 policies can reach 2.6 GHz and the GPU maximum is 836 MHz. The 886 MHz GPU entry in the stock calibration data belongs to another operating range.

[Silicon qualification](../drivers/rust/hw/src/silicon.rs) reads selected fields in the bootloader's little-endian devinfo tag. The speed bin, EEM revision, calibrated CPU and GPU banks, and leakage bins must match. No serial number is used. A missing, differently sized or nonmatching tag leaves the original voltage tables in place. These fields identify a calibration profile. They cannot establish the minimum stable voltage of every part that matches it.

The board does not start the 4.14 EEM controller at runtime. The reference selectors for the Energy Model use warm EEM values observed on the characterized 26G26G board. In the original 6.18 port, 46 CPU points had one extra 6.25 mV step. Both 2.6 GHz points already requested selector 142 (887.5 mV).

## Scheduling and steady load

The three CPU policies use the native 6.18 schedutil governor and the Linux Energy Model. On matching silicon, the LITTLE, BIG and PRIME rate limits are 7, 7 and 4 ms respectively. The driver still advertises 200 µs transition latency. CPUFreq remains responsible for initial clock alignment, policy transitions, frequency statistics and hotplug. [The EM](../drivers/rust/hw/src/cpufreq/energy.rs) uses UPOWER's per-core dynamic power rescaled to the warm reference voltage and SPOWER leakage interpolated at 45 °C. The prior UPOWER totals used voltages up to 1.05 V. Linux caches per-core costs at registration, so the model excludes temporary voltage margins and other cores' votes on the same supply. Use it for scheduling estimates. Measure workload energy separately.

The worker already used to drain stale NOHZ frequency votes also measures busy time on CPUs 4–7. Five consecutive observations at or above three busy cores permit a sustained target. Short work and a single busy foreground core can use the full range. Activity below 2.25 cores, a long sampling gap or a missing temperature sample releases the target. The policy applies a soft upper bound through CPUFreq. A higher requested minimum can override the soft bound up to an available OPP, subject to the existing thermal, PowerHAL and Linux ceilings.

While either A78 policy is active, a brief return of its peer to the hardware floor keeps the busy-time baseline. The NOHZ check still requires two samples above the floor. If both policies stop needing checks, the worker clears the four baselines and the parallel target together. CPU offline, a governor change and system suspend also invalidate stale observations.

| Sustained regime | LITTLE MHz | BIG MHz | PRIME MHz |
|---|---:|---:|---:|
| Below 75 °C | 2000 | 1740 | 1820 |
| From 75 °C | 1800 | 1740 | 1820 |
| From 80 °C | 1625 | 1740 | 1820 |

These thresholds use the hottest CPU sensor. After entering the middle tier the driver waits for a reading below 65 °C before returning to the first tier. After entering the hottest tier it waits for a reading below 70 °C before relaxing the limit. This prevents the temperature drop just after an unrestricted burst from immediately reversing the decision. All three tiers use the same A78 PP selector of 110 before adjustment. The normal CCI vote falls from 1021 to 949 MHz at the middle tier. Independent thermal controls can impose lower ceilings at any time.

The CPUFreq driver records a hard thermal ceiling before attempting rail recovery. An interrupted voltage transaction is reconciled against its two known endpoints before any other change. On a failed downshift the worker asks Linux to reevaluate the policy after recovery. A detected mismatch between programmed clocks and committed CPU rates inhibits further clock writes and protects the shared rails.

### Compiling while using the phone

The frequency controller applies automatically. CPU time is a separate choice. Run `sh scripts/chopin-build.sh ninja -j8` from a checkout inside a Linux container to give foreground work priority. The wrapper uses Linux `SCHED_IDLE` for the build and its children, with `nice -n 15` as a fallback. It leaves all permitted cores available. A busy foreground can delay a background build, so use the normal build command when completion time matters most. No container startup files or system CPU groups are changed.

## Voltage sequencing

* SP is the larger of the LITTLE and CCI votes. PP is the larger of BIG and PRIME. CCI retains its original votes. VSRAM stays at least 100 mV above VPROC with a 750 mV floor, subject to the original boot handoff exception.
* Each step writes one selector, moves at most eight steps and checks the buck and SRAM feedback. Upward steps crossing the SRAM floor use the smallest initial step that permits full subsequent steps. The rise time uses 10 mV/µs plus a 7 µs allowance. Handoff and falling steps retain the original 15 µs wait.
* VGPU uses the MT6893 rise and fall rates with the stock 9 µs allowance and a bounded feedback poll. Unknown or disabled starting states retain the full wait. MFG checks the actual SP VBUCK1 and MT6359P VSRAM_OTHERS outputs through `chopin_cpufreq_verify_gpu` under the shared transaction mutex. Only MFG owns the GPU frequency and voltage sequence.
* Voltage reductions start no earlier than 90 seconds after boot. They require valid LVTS readings from all participating sensors. Cold, hot, missing or expired readings withdraw the reduction. The CPU worker drains pending steps before suspend. MFG invalidates readings across power cycles and powers up on the nominal curve.

The characterized warm profile requests up to five 6.25 mV steps below the prior tables. This leaves one selector of margin above the lowest trial wherever a floor or taper does not already constrain the request. CPU reductions beyond the first step taper toward selector 96 at low voltage and disappear at or above warm selector 132. Both 2.6 GHz entries stay unchanged. The CPU controller starts with all sensors in 30–75 °C, reduces to the EEM reference at 75 °C, and revokes all reductions at 80 °C or at 25 °C and below. Full reductions require cooling to 70 °C. The GPU starts with both sensors in 30–70 °C and revokes the reduction at or below 25 °C or at or above 75 °C. The GPU floor is 550 mV and VSRAM is 750 mV.

The release worker returns to the original CPU voltage requests when both A78 policies are at their hardware floors and LITTLE runs below 1250 MHz. This lets the worker stop polling at idle. An active peer or a request from CCI can change the shared supply at the same CPU frequency. A table of voltage requests alone cannot predict battery power.

The board continues to use AP-side CPU DVFS. The 4.14 hybrid driver initialized the PVT and CCI repository, exchanged control messages through MCUPM mailbox 1 and consumed asynchronous frequency feedback. The mailbox 3 setup in the 6.18 low-power driver controls sleep. It does not establish CPU DVFS ownership. A switch to firmware control must also coordinate the shared FHCTL registers with MFG and establish unambiguous recovery after an IPI timeout. This change sends no new MCUPM commands.

## Mali activity accounting

The native Linux 6.18 simple_ondemand governor uses a 54% up threshold and 13 percentage points of hysteresis. A sample at 800 MHz or above with at least 48% busy time arms a two-sample hold. While armed, the up threshold is 52% and the lower threshold is 15%. This keeps a brief scheduling gap from dropping a busy renderer into a low OPP. Idle, demand at or below 15%, a lower current OPP or a power cycle clears the hold. The driver leaves the PM counters and devfreq limits intact.

Two more decisions use graphics samples lasting at least 10 ms. This excludes short OPP notifications and work flagged as compute only. The JM graphics counter includes both OpenGL ES and Vulkan draws.

* After two consecutive samples at 650 MHz or higher with more than 41% busy time, keep the current OPP for one isolated gap if utilization remains above 25% and the proportional target falls to 593 MHz or lower. A second weak sample follows the usual governor rule. A new pair of busy samples is required before another hold.
* After two consecutive samples at 800 MHz or higher with at least 48% busy time, request a 750 MHz minimum on the four A55 cores for 200 ms. This shortens CPU submission and fence handling under a busy renderer. Further qualifying samples renew the deadline. CPUFreq applies its own thermal and policy limits. Neither A78 policy receives a minimum.

Only the ordered devfreq workqueue acquires the LITTLE policy reference and frequency QoS request. It rechecks the live policy at expiry, including during continuous use, and releases the request before its reference. Suspend invalidates the deadline and queues immediate expiry. Teardown stops producers, cancels the timer, drains the queue and releases any remaining request. These operations take place outside the hardware and metrics spinlocks.

On the JM path a newly submitted or released job always updates activity. Revisiting an already accounted job can skip the redundant locked slot scan when tracing is disabled. A newer HEAD timestamp still advances the counters. Successful runtime resume rebases the devfreq sampling cursor and clears the sample history under the same metrics lock. It preserves all other readers' cumulative values.

The shader idle timer uses the configured interval multiplied by the tick count as a monotonic deadline. A new idle request can postpone or advance it. The default remains 10 ms. A hit keeps the timer armed to preserve the cancellation handshake, with no need to wake at every 400 µs tick. The separate runtime autosuspend policy is unchanged.

A failed GPU power request does not grant a runtime PM reference. Register access, reset, MMU restoration and interrupts require confirmed power. The job scheduler retries a pending queue with a capped backoff through freezable work and rechecks the live context list. Privileged contexts acquire a temporary power reference before entering their scheduling wait. An unconfirmed clock forces recovery to 750 mV before any further frequency change.

CCCI reads the RTC crystal-population flag under its event spinlock. CPUFreq captures the fixed bit once at probe and publishes it with an atomic load/store pair. The modem query is independent of the sleeping DVFS mutex and the PMIC bus.

## Validation

The Rust hardware tests run in both Cargo configurations. The Kleaf build must also compile the platform shells, verify KMI imports and CRCs, and check module signatures. The 4.14 reference and a saved device tree can be checked offline with `python3 scripts/parity/energy_opp.py <legacy-kernel> <live.dtb>`.

Fault injection covers an accepted PMIC write followed by a timeout, a late PMIF response, an unexpected FHCTL rate, a failed reset, a partial power transition and concurrent temperature updates. The GPU may only report a successful power transition after the regulator request and actual enable agree.

The lab build exposes privileged, nonpersistent CPU and GPU trials in `/proc/cpufreq` and `/proc/chopin_mfg`. Inspect the applied level, actual selectors, fault and recovery fields during a sweep. An inactive GPU has no live feedback. A test interrupted by a thermal limit or fallback does not qualify the requested voltage at that OPP. Release builds omit the trial interfaces.

## Reading measurements

* For a frequency sweep, set matching minimum and maximum votes for the test policy. Leave hard thermal limits enabled. Pin the CPU workers to the tested cluster and hold the other CPU clusters at their hardware floors. Check the frequency snapshots and CPUFreq residency deltas. Repeat a throttled point or mark it unavailable.
* Use the same C++20 sources and verify every object against a reference. A throughput result counts complete groups of 16 translation units. Measure single-cluster scaling separately from the normal eight-worker scheduler, which can distribute work across clusters.
* For GPU saturation, hold a Vulkan arithmetic pass at 1080 × 2400 and validate the rendered image. Fixed-rate tests use per-frame completion fences. Count late and skipped slots separately. An offscreen submission deadline is distinct from a SurfaceFlinger presentation deadline.
* Keep display brightness and the workload fixed within each comparison. When USB power is present, input-current negotiation cannot measure energy consumption. Use confirmed battery discharge and integrate voltage times current over fresh gauge samples. Divide verified throughput by the resulting mean whole-device watts. The raw charge counter provides a second estimate at 1 mAh granularity.
* The gauge refresh period is roughly ten seconds. Short differences can be dominated by that interval, background work or temperature. Compare efficiency within a workload, and include achieved throughput and frame deadlines before choosing a setting.
