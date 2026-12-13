"""Extract a small allowlisted report from a private diagnostic console."""
import argparse
import hashlib
import json
from pathlib import Path
import re

parser = argparse.ArgumentParser()
parser.add_argument('log', type=Path)
parser.add_argument('image', type=Path, help='uncompressed Image')
parser.add_argument('--previous', type=Path, help='reject a stale pstore record')
parser.add_argument('--rtc-window', type=int, nargs=2, metavar=('BEGIN', 'END'),
                    help='host Unix seconds bounding the diagnostic boot')
parser.add_argument('--expect', nargs='*', default=[])
args = parser.parse_args()
raw = args.log.read_bytes()
if args.previous and args.previous.read_bytes() == raw:
    raise SystemExit("Identical previous pstore record, ignoring stale evidence")
text = raw.decode("utf8", errors="replace")
lines = re.sub(r'^\[\s*[0-9.]+\]\[\s*T\d+\] ', '', text,
               flags=re.M).splitlines()
joined = ''.join(lines)
report = {"kernel_sha256": hashlib.sha256(args.image.read_bytes()).hexdigest()}
for key, pattern in {
    'release': r'chopin init (6\.18\.[0-9]+-android17-[0-9]+[a-z0-9.-]*) ',
    'online': r'chopin /sys/devices/system/cpu/online (\d+(?:-\d+)?)',
    'entry': r'All CPU\(s\) started at (EL[12])',
    'mode': r'kvm \[1\]: (Hyp nVHE|Protected hVHE|Protected nVHE|VHE) mode initialized',
    'ksud': r'chopin /ksud Kernel Version: (\d+)',
}.items():
    m = re.search(pattern,text)
    if m:
        report[key] = m[1]
for key, pattern in {
    "native_chopin": "Machine model: MT6891Z/CZA",
    "kvm": "chopin /kvm KVM guest exit=6 result=42 PASS",
    "linux_guest": "chopin /vm/linux GUEST_TIMER_FORK_42_PASS",
    "two_cpu_guest": "chopin /vm/linux GUEST_AFFINITY_PASS cpus=2 parent=0 child=1",
    "guest_shutdown": "chopin /vm/linux guest PSCI shutdown",
    "namespaces": "chopin namespaces exit=0 signal=0",
    "alpine": "chopin ds-run ALPINE_IO_42_PASS",
    "alpine_stopped": "chopin ds-stop status=0",
    "tee_version_ioctl": "chopin OP-TEE version ioctl PASS",
    "mitee_registered": "chopin: MiTEE static transport registered",
    "usb_enumerated": "/state configured",
    "end": "chopin diagnostic complete",
    "simpledrm": "[drm] Initialized simpledrm ",
    "fb_1080x2400": "chopin fb0 1080x2400 bpp=32 stride=4320",
    "fb_roundtrip": "chopin fb0 stripe_readback=1 restored=1",
}.items():
    report[key] = pattern in text
report["ufs_gpt"] = bool(re.search(r'chopin UFS GPT sector=\d+ PASS',text))
report["warnings"] = text.count('WARNING: CPU:')
report["pkvm_iommu_error"] = "Failed to init iommu driver" in text
report["ksud_timeout"] = "chopin /ksud exit=-1 signal=14" in text
report["panic"] = "Kernel panic" in text
if 'chopin /kvm-io ' in text:
    io = [line.split("chopin /kvm-io ", 1)[1].strip() for line in lines
          if "chopin /kvm-io " in line]
    report["kvm_capabilities"] = {
        k: int(v) for k, v in re.findall(r'^CAP ([A-Z0-9_]+) (-?\d+)$', '\n'.join(io), re.M)}
    report['vhost_net_negotiated'] = 'VHOST /dev/vhost-net negotiation=1 errno=0' in io
    report['vhost_vsock_negotiated'] = 'VHOST /dev/vhost-vsock negotiation=1 errno=0' in io
    report['dirty_page_masks'] = [int(x[11:], 16) for x in io if x.startswith('DIRTY mask=')]
    exits = [x for x in io if x.startswith('MMIO addr=')]
    report['irqfd'] = ('IRQFD_SPI32_PENDING_CLEAR_PASS' in io and exits[:5] ==
                       ['MMIO addr=40000 data='+v for v in ('0','2a','1','0','41')])
    extra = exits[7:]
    if extra:
        report['irqfd_level_resample'] = (
            report['kvm_capabilities'].get('IRQFD_RESAMPLE') == 1 and
            extra == ['MMIO addr=40000 data='+v for v in
                      ('2', '21', '0', '3ff', '21', '0', '3ff', '3ff')] and
            [x for x in io if x.startswith('LEVEL_SPI33 ')] == [
                f'LEVEL_SPI33 round={i} resample=1 idle=1023' for i in (1, 2)] and
            'IRQFD_LEVEL_RESAMPLE_DEASSIGN_PASS' in io and 'exit=0 signal=0' in io)
    report['ioeventfd'] = ('IOEVENTFD_MATCH_DEASSIGN_PASS' in io and exits[5:7] ==
                           ['MMIO addr=50000 data=4d','MMIO addr=50000 data=2a'])
    report['dirty_logging'] = ('DIRTY_LOG_REPROTECT_PASS' in io and
                                report['dirty_page_masks'] == [0, 2, 0, 2, 0, 4, 0])
    report['io_pass'] = ('exit=0 signal=0' in io and (not extra or report['irqfd_level_resample'])
                         and all(report[k] for k in
        ('irqfd', 'ioeventfd', 'dirty_logging', 'vhost_net_negotiated', 'vhost_vsock_negotiated')))
if 'chopin /droidspaces {' in joined:
    check, _ = json.JSONDecoder().raw_decode('{' + joined.split('chopin /droidspaces {',1)[1])
    keys = """root kernel_version pid_ns mnt_ns uts_ns ipc_ns pivot_root procfs sysfs seccomp
    epoll signalfd pty devpts loop ext4 cgroup2 cgroup_ns mount_api devtmpfs fuse tun
    overlayfs net_ns bridge veth macvlan ipv6_nat memory_limit swap_limit cpu_limit
    cpu_accounting pids_limit cpu_pinning user_ns""".split()
    report['ds_checks'] = sum(check.get(k)==1 for k in keys)
    report['ds_failed_or_missing'] = [k for k in keys if check.get(k)!=1]
    report['droidspaces'] = check.get('requirements_met') == 1
vcpu = re.search(r'chopin /vm/linux KVM max_vcpus=(\d+) requested=(\d+)', text)
if vcpu:
    count = int(vcpu[2])
    if not 1 <= count <= 8:
        raise SystemExit("Unexpected vCPU request")
    report['requested_vcpus'] = count
    report['host_vcpu_limit'] = int(vcpu[1])
    mask = re.search(r'chopin /vm/linux GUEST_CPU_TIMER_MASK=([0-9a-f]{2})\b', text)
    report['timer_mask'] = mask[1] if mask else None
    report['every_vcpu'] = bool(
        mask and int(mask[1], 16) == (1 << count) - 1 and
        f'GUEST_AFFINITY_PASS cpus={count} parent=0 child={count-1}' in text and
        'chopin /vm/linux exit=0 signal=0' in text and report['linux_guest'] and
        report['guest_shutdown'])
if 'chopin CFS throttle' in text:
    caps = {}
    for label, path in {
        'quota_us':'/dev/cpuctl/droidspaces/probe/cpu.cfs_quota_us',
        'period_us':'/dev/cpuctl/droidspaces/probe/cpu.cfs_period_us',
        'memory_bytes':'/sys/fs/cgroup/droidspaces/probe/memory.max',
        'swap_bytes':'/sys/fs/cgroup/droidspaces/probe/memory.swap.max',
        'pids':'/sys/fs/cgroup/droidspaces/probe/pids.max'
    }.items():
        match = re.search(r'chopin ' + re.escape(path) + r' (\d+)\b', text)
        if match:
            caps[label] = int(match[1])
    expected = dict(quota_us=50000, period_us=100000, memory_bytes=67108864, swap_bytes=0, pids=32)
    throttle = re.search(r'chopin CFS throttle before=(\d+) after=(\d+)', text)
    report['hybrid_limits'] = caps
    report['hybrid_pass'] = bool(caps == expected and throttle and
                                 int(throttle[2]) > int(throttle[1]) and
                                 report['alpine'] and report['alpine_stopped'])
    if throttle:
        report['nr_throttled'] = [int(throttle[1]), int(throttle[2])]
key = re.search(r'chopin pmic key_power=(\d+) key_irqs=(\d+)', text)
if key:
    report['pmic_power_key'] = key[1] == '1'
    report['pmic_key_irqs'] = int(key[2])
    report['power_key_wake_verified'] = False
if 'chopin usb_supply ' in text:
    states = re.findall(r'chopin usb_supply ([123]) present=([01]) online=([01])', text)
    report['usb_supply_active'] = 'chopin MT6359 CHRDET=1 (read-only)' in text
    report['usb_supply_samples'] = len(states)
    report['usb_supply_connected'] = states == [(str(i), '1', '1') for i in range(1,4)]
if 'chopin battery ' in text:
    props = ('capacity', 'temp', 'voltage_now', 'current_now', 'current_avg', 'charge_counter',
             'charge_full', 'charge_full_design', 'cycle_count', 'present')
    readings = re.findall(r'chopin battery ([123]) ([a-z_]+) (-?[0-9]+)\b', text)
    points = {(int(i), name): int(val) for i, name, val in readings if name in props}
    fields = {(i, name) for i in range(1, 4) for name in props}
    report['gauge_complete'] = len(readings) == len(fields) and set(points) == fields
    if report['gauge_complete']:
        report['gauge_active'] = 'chopin BQ27Z561 read-only measurements active' in text
        samples = [{k: points[(i, k)] for k in props} for i in range(1,4)]
        report['gauge_plausible'] = all(
            x['present'] == 1 and 0 <= x['capacity'] <= 100 and 0 < x['temp'] < 500 and
            2500000 < x['voltage_now'] < 4900000 and x['charge_full_design'] == 5000000 and
            0 <= x['charge_counter'] <= x['charge_full'] * 1.1 and
            0 < x['charge_full'] <= 5500000 and 0 <= x['cycle_count'] < 65535
            for x in samples)
        report['gauge_samples'] = [{k: v for k, v in x.items() if k != 'cycle_count'}
                                   for x in samples]
if 'chopin /kvm-pmu ' in text:
    pmu = re.findall(r'chopin /kvm-pmu PMU cpu=(\d+) advanced=1 stopped=1', text)
    count = re.search(r'chopin /kvm-pmu PMU_PASS cpus=(\d+)', text)
    report['pmu_passed_cpus'] = list(map(int, pmu))
    report['pmu_cycle_counter'] = bool(count and pmu and
        report['pmu_passed_cpus'] == list(range(int(count[1]))) and
        report.get('online') == ('0' if count[1] == '1' else '0-' + str(int(count[1]) - 1)) and
        'chopin /kvm-pmu exit=0 signal=0' in text)
if 'chopin held KVM' in text:
    held = text.find('chopin held KVM ready=42')
    resumed = text.find('chopin held KVM result=84 PASS')
    report['held_vcpu'] = 0 <= held < resumed < text.find('chopin held KVM continued')
    report['held_vcpu_across_freeze'] = (report['held_vcpu'] and
        held < text.find('chopin rtc armed=4 freeze=1') < text.find('chopin freeze RTC PASS') < resumed)
if 'chopin /sys/class/rtc/rtc0/name ' in text:
    stamp = re.search(r'chopin /sys/class/rtc/rtc0/since_epoch (\d+)', text)
    if args.rtc_window:
        begin, end = args.rtc_window
        if not 0 < end - begin <= 180:
            raise SystemExit("Invalid RTC observation window")
        report['rtc_time_in_window'] = bool(stamp and begin <= int(stamp[1]) <= end)
    report['rtc_mt6359'] = 'mt6359-rtc' in text and 'registered as rtc0' in text
    report['rtc_wake_enabled'] = 'chopin /sys/class/rtc/rtc0/device/power/wakeup enabled' in text
    wdt = re.search(r'chopin rtc watchdog=(\d+)', text)
    report['rtc_watchdog_seconds'] = int(wdt[1]) if wdt else 0
    events = [tuple(map(int, e)) for e in re.findall(
        r'chopin rtc event=(\d) cleared=(\d) delta=(-?\d+) elapsed_ms=(-?\d+)', text)]
    report['rtc_elapsed_ms'] = [e[3] for e in events]
    report['rtc_alarm'] = bool(report['rtc_mt6359'] and report['rtc_watchdog_seconds'] >= 20
                               and events and events[0][:2] == (1, 1) and 2 <= events[0][2] <= 4
                               and 900 <= events[0][3] < 4000 and 'chopin rtc alarm PASS' in text)
    pm = re.search(r'chopin devices write=(\d) reset=(\d) elapsed_ms=(\d+)', text)
    report['pm_device_test'] = bool(pm and pm[1] == pm[2] == '1' and 4900 <= int(pm[3]) < 15000
                                    and 'PM: suspend exit' in text)
    if pm:
        report['pm_device_test_ms'] = int(pm[3])
    sleep = re.search(r'chopin freeze write=(\d) before=(\d+) after=(\d+) '
                      r'returned_ms=(\d+) awake_ms=(\d+)', text)
    report['s2idle_rtc'] = False
    report['rtc_pm_cycle'] = False
    if sleep:
        ok, before, after, elapsed, awake = map(int, sleep.groups())
        report.update(suspend_return_ms=elapsed, suspend_awake_ms=awake,
                      suspend_success_delta=after-before)
        wake = re.search(r'PM: pm_system_irq_wakeup: (\d+) triggered mt6358-irq', text)
        report['pmic_irq_wake'] = bool(wake and
            f'chopin /sys/power/pm_wakeup_irq {wake[1]}\n' in text)
        report['rtc_pm_cycle'] = bool(report['rtc_alarm'] and len(events) == 2 and
            events[1][:2] == (1, 1) and 4 <= events[1][2] <= 6 and ok and
            after == before + 1 and 2500 <= elapsed <= 5500 and report['pmic_irq_wake'] and
            'PM: suspend entry (s2idle)' in text and 'PM: suspend exit' in text and
            'chopin freeze RTC PASS' in text)
        report['s2idle_rtc'] = report['rtc_pm_cycle'] and elapsed - awake > 2000
        report['timekeeping_suspended_ms'] = elapsed - awake
        if 'chopin USB pre-suspend checkpoint' in text:
            first_usb, _, rest = text.partition('chopin USB pre-suspend checkpoint')
            middle, _, last_usb = rest.partition('chopin USB post-suspend checkpoint')
            report['usb_suspend_restore'] = bool(report['s2idle_rtc'] and
                '/state configured' in first_usb and '/state configured' in last_usb and
                'chopin s2idle USB2 clocks retained' in middle and
                'chopin s2idle USB2 restoring gadget' in middle and
                'ip sleep failed' not in text)
        samples = re.findall(r'chopin idle phase=([01]) cpu=([0-7]) count=(\d+)', text)
        if samples:
            values = {(int(phase), int(cpu)): int(n) for phase, cpu, n in samples}
            if len(samples) == len(values) == 16:
                delta = [values[1, cpu] - values[0, cpu] for cpu in range(8)]
                report['idle_s2idle_entries'] = delta
                report['idle_all_cpus'] = (min(delta) > 0 and
                    'chopin WFI timer profile registration=0' in text and
                    '/cpuidle/current_driver chopin-wfi' in text)
    report['post_pm_kvm'] = ((report['rtc_pm_cycle'] or report['pm_device_test']) and
        text.find('chopin /kvm KVM guest exit=6 result=42 PASS') > max(
            text.find('chopin freeze RTC PASS'), text.find('chopin devices write='), 0))
if light := re.search(r'chopin light rev=([a-f0-9]{2}) config=([a-f0-9]{2})/([a-f0-9]{2}) '
                      r'level=(\d+) enable=([a-f0-9]{2}) bias=([a-f0-9]{2})', joined):
    report['lm36273'] = dict(revision=light[1], config=[light[2], light[3]],
                            level=int(light[4]), enable=light[5], bias=light[6])
    report['light_active'] = light[5] == '17' and 0 < int(light[4]) <= 2047
if 'chopin /sys/firmware/chopin_scanout ' in text:
    initial = re.findall(r'chopin 2l pipe=([01]) src=([0-3]) fifo=([0-9a-f]+) gmc=([0-9a-f]+) '
                         r'req=([0-9a-f]+) rdma=([0-9a-f]+)', text)
    if initial:
        report['ovl_initial'] = [dict(pipe=int(i), layers=int(s), fifo=f, gmc=g, issue=r, rdma=t)
                                  for i,s,f,g,r,t in initial]
        diffs = re.findall(r'chopin ovl initial=(\d) apply=(\d) diff=([0-9a-f]+)/([0-9a-f]+)', text)
        report['ovl_direct_differences'] = [[int(a,16), int(b,16)] for _,_,a,b in diffs]
        report['ovl_matches_direct_link'] = (len(diffs) >= 4 and
            all(x[1:] == ('0', '0', '0') for x in diffs))
    gmc = re.findall(r'chopin gmc pipe=([01]) size=(\d+),(\d+) pre=([0-9a-f]+) ultra=([0-9a-f]+) '
                     r'req=([0-9a-f]+) urgent=([0-9a-f]+)', text)
    if gmc:
        report['rdma_gmc_initial'] = [dict(pipe=int(i), width=int(w), height=int(h),
            pre=pre, ultra=ultra, req=req, urgent=urgent) for i,w,h,pre,ultra,req,urgent in gmc]
        applied = re.findall(r'chopin rdma initial=(\d) apply=(\d) diff=([0-9a-f]+)/([0-9a-f]+)', text)
        report['rdma_field_differences'] = [[int(a,16), int(b,16)] for _,_,a,b in applied]
        report['rdma_qos_verified'] = bool(len(applied) >= 4 and applied[0][:2] == ('1', '1')
            and 'chopin rdma QoS verified' in text and 'chopin rdma QoS readback mismatch' not in text
            and all(x[2:] == ('0','0') for x in applied[1:]))
    from scan_metrics import read_bus, read_pipes
    if bus := read_bus(text):
        report['display_bus'] = bus
        mode = bus[0]['mode']
        report['display_bus_complete'] = (
            len(bus) >= 4 and bus[0]['initial'] and not any(x['initial'] for x in bus[1:])
            and all(x['mode'] == mode for x in bus))
        report['bus_observe_only'] = (mode == 1 and 'chopin bus readback' not in text)
        if mode in (2, 3):
            def settings(x):
                return [(p['weight'], p['limit']) for p in x['ports']]
            init = settings(bus[0])
            expected = ([(max(w, 7), max(n, 24)) for w, n in init] if mode == 2 else init)
            emi = bus[0]['emi_mask'] if mode == 2 else 0xc0000
            report['bus_setting_changed'] = expected != init or emi != bus[0]['emi_mask']
            report['bus_config_verified'] = bool(report['display_bus_complete'] and
                re.findall(r'chopin bus readback mode=(\d) ok=(\d)', text) == [(str(mode),'1')]
                and all(settings(x) == expected and x['emi_mask'] == emi for x in bus[1:]))
    metrics = read_pipes(joined)
    if metrics:
        report['display_pipe_observations'] = metrics
        report['both_pipes_in_range'] = ([p['pipe'] for p in metrics[:8]] == [0, 1] * 4 and
                                          all(p['invalid'] == 0 for p in metrics))
    report['display_bus_masks'] = [dict(request=m[:3], ack=m[3:]) for m in re.findall(
        r'chopin disp request=([a-f0-9]+)/([a-f0-9]+)/([a-f0-9]+) '
        r'ack=([a-f0-9]+)/([a-f0-9]+)/([a-f0-9]+)', text)]
    fields = ('power', 'isolated', 'pins', 'gates', 'dsi', 'mode', 'height', 'samples')
    sides = ('enable_bits', 'source', 'pitch', 'changes', 'wraps')
    path_pattern = r'(\d+),(\d+),(\d+),(\d+),(\d+)'
    pattern = (r'chopin /sys/firmware/chopin_scanout ' +
               ' '.join(name + r'=(\d+)' for name in fields) +
               ' left=' + path_pattern + ' right=' + path_pattern)
    if 'chopin dwell ' in text:
        series = []
        extended = pattern.replace('chopin /sys/firmware/chopin_scanout ',
                                   r'chopin dwell (idle|before|copy|written|blank|unblank) ms=(\d+) ')
        for m in re.finditer(extended, joined):
            vals = list(map(int, m.groups()[2:]))
            series.append(dict(phase=m[1], uptime_ms=int(m[2]), **dict(zip(fields, vals[:8])),
                               left=dict(zip(sides, vals[8:13])), right=dict(zip(sides, vals[13:]))))
        report['dwell_stages'] = series
        expected = ['idle'] * 8 + ['before'] + ['copy'] * 7 + ['written', 'blank', 'unblank']
        report['dwell_completed'] = (expected == [v['phase'] for v in series] and
            'chopin dwell finished frames=120' in text and
            all(a['uptime_ms'] < b['uptime_ms'] for a,b in zip(series,series[1:])))
        report['dwell_motion'] = report['dwell_completed'] and all(
            s['samples'] == 100 and s[side]['changes'] > 10 and s[side]['wraps'] > 0
            for s in series for side in ('left', 'right'))
        if 'chopin load workers=' in text:
            load = []
            for part in joined.split('chopin load workers=')[1:]:
                match = re.match(r'(\d+)', part)
                stat = re.search(r'chopin load ready=(\d+) completed=(\d) mib=(\d+) duration_ms=(\d+)', part)
                if not match or not stat:
                    continue
                workers = int(match[1])
                ready, ok, mib, duration = map(int, stat.groups())
                group = read_pipes(part)
                load.append(dict(workers=workers, ready=ready, completed=bool(ok), mib=mib,
                                 duration_ms=duration, samples=len(group),
                                 output_changes=[v['output_changes'] for v in group],
                                 underflow=any(v['ovl_underflow'] or v['rdma_underflow'] for v in group)))
            report['memory_pressure'] = load
            report['memory_pressure_completed'] = (
                [l['workers'] for l in load] == [1, 2, 4, 8] and
                all(l['completed'] and l['ready'] == l['workers'] and l['mib'] > 0
                    for l in load) and 'chopin memory test finished' in text)
        readings = re.findall(r'chopin dwell temp=(\d+) cell=(\d+)', text)
        if readings:
            report['dwell_peak_mC'] = max(int(x[0]) for x in readings)
            report['dwell_peak_battery_dC'] = max(int(x[1]) for x in readings)
    scans = []
    for match in re.finditer(pattern, joined):
        vals = list(map(int, match.groups()))
        scans.append(dict(zip(fields, vals[:8]), left=dict(zip(sides, vals[8:13])),
                          right=dict(zip(sides, vals[13:]))))
    report['scanout'] = scans
    report['scanout_samples_valid'] = len(scans) == 3 and all(
        x['power'] == 1 and x['isolated'] == 0 and x['samples'] == 100 for x in scans)
    report['rdma_both_moving'] = report['scanout_samples_valid'] and all(
        x[k]['changes'] > 10 and x[k]['wraps'] > 0 for x in scans for k in ('left', 'right'))
    wire = re.findall(r'chopin stream initial=([01]) start=([01]) busy=([01]) hs=([01]) '
                      r'wc=(\d+) states=([0-9a-f]+) video=(\d+)', text)
    if wire:
        report['dsi_stream'] = [dict(initial=int(a), start=int(b), busy=int(c), hs=int(d),
                                     word_count=int(e), states=int(f,16), video_samples=int(g))
                                for a,b,c,d,e,f,g in wire]
        report['dsi_enable_write_observed'] = 'chopin DSI enable readback=' in text
        report['dsi_enable_readback'] = 'chopin DSI enable readback=1' in text
        video = [r for r in report['dsi_stream'] if not r['initial']]
        report['dsi_video_state'] = len(video) >= 3 and all(
            r['start'] and r['busy'] and r['hs'] and r['video_samples'] > 0 for r in video)
    report['dsi_enable_bit_with_rdma_motion'] = len(scans) == 3 and all(
        x['power'] and not x['isolated'] and x['gates'] == 15 and x['dsi'] and
        x['mode'] in (1, 2, 3) and x['height'] == 2400 and x['samples'] == 100 and
        all(x[k]['changes'] > 10 and x[k]['wraps'] > 0 for k in ('left', 'right'))
        for x in scans)
    report['lk_primary_selected'] = len(scans) == 3 and all(
        x[k]['enable_bits'] == 7 and x[k]['source'] == 1 and x[k]['pitch'] == 4352
        for x in scans for k in ('left', 'right'))
    report['lk_video_active'] = bool(report['lk_primary_selected'] and
        report['rdma_both_moving'] and report.get('dsi_video_state') and
        all(x['gates'] == 15 and x['mode'] == 1 and x['height'] == 2400 for x in scans))
    report['physical_panel_verified'] = False
    pins = re.findall(r'chopin eint19 input=([01]) output=([01]) mux=(\d+)', text)
    if pins:
        report['touch_line'] = [dict(high=int(v), output=int(d), mux=int(m)) for v,d,m in pins]
if 'chopin-ts ' in text:
    startup = re.findall(r'chopin-ts early=(\d+) pid_ok=([01]) valid=([01]) blank=([01]) '
                         r'state=([a-f0-9]{2})', text)
    if startup:
        report['touch_startup'] = [dict(early_irqs=int(irq), expected_project=pid == '1',
            packet_decoded=valid == '1', packet_all_zero=blank == '1', state=state)
            for irq, pid, valid, blank, state in startup]
    retry = re.search(r'chopin touch retry uptime_ms=(\d+)', text)
    if retry:
        report['touch_reprobe_ms'] = int(retry[1])
        report['touch_rebound'] = 'chopin touch rebound' in text
        report['touch_reprobe_a3'] = bool(re.search(
            r'chopin /sys/bus/spi/devices/spi0\.0/reset_state a3\b', text[retry.end():]))
    report['touch_late_states'] = re.findall(
        r'chopin /sys/bus/spi/devices/spi0\.0/reset_state ([0-9a-f]{2})\b', text)
    ids = re.findall(r'chopin-ts trim=([0-9a-f]{2}:[0-9a-f]{6})', text)
    report['touch_spi_attempts'] = len(ids)
    report['touch_spi_all_high'] = bool(ids) and set(ids) == {'ff:ffffff'}
    report['touch_chip_match'] = any(re.fullmatch(r'(0c|0d|0e|20):726603', x) for x in ids)
    report['touch_firmware'] = bool(re.search(
        r'chopin-ts state=a[1-9a-f] fw=0b/f4 grid=16x36\b', text))
    report['touch_normal_run'] = 'chopin-ts state=a3 fw=0b/f4 grid=16x36' in text
    if startup:
        report['touch_a3_at_initial_check'] = report['touch_normal_run']
        report['touch_normal_run'] = bool(report['touch_firmware'] and
            startup[-1][-1] == 'a3' and len(report['touch_late_states']) >= 3 and
            set(report['touch_late_states']) == {'a3'})
    report['touch_sram_verified'] = 'chopin-ts SRAM verified regions=5 bytes=97960' in text
    if crc := re.search(r'chopin-ts CRC flags=([0-9a-f]{2}) golden=([01]) ilm=([01]) dlm=([01])', text):
        report['touch_crc_done_no_errors'] = (int(crc[1], 16) & 7) == 4
        report['touch_crc_matches_original_ilm'] = crc[3] == '1'
        report['touch_crc_matches_original_dlm'] = crc[4] == '1'
    report['touch_timeout'] = 'error -ETIMEDOUT: chopin-ts initialization failed' in text
    report['touch_input_ready'] = (report['touch_chip_match'] and report['touch_firmware'] and
                                   'chopin-ts ready slots=10 irq=' in text)
if 'chopin thermal ' in text:
    from chopin_thermal import DOMAINS
    names = sorted('lvts-' + n for _, _, sensors in DOMAINS.values() for n in sensors)
    reads = re.findall(r'chopin thermal ([123]) (lvts-[a-z0-9]+) (-?[0-9]+|unavailable)', text)
    samples = {(int(i), name): int(val) for i, name, val in reads if val != 'unavailable'}
    expected = {(i, n) for i in range(1, 4) for n in names}
    report['thermal_count'] = len(samples)
    report['thermal_missing'] = sorted(expected - set(samples))
    # Reject missing, duplicate and out-of-range readings in this short room-temperature trial.
    report['thermal_complete'] = len(reads) == len(expected) and set(samples) == expected and all(
        0 < temp < 90000 for temp in samples.values())
    report['thermal_millidegrees'] = {
        n: [samples.get((i, n)) for i in range(1, 4)] for n in names}
    report['thermal_changing'] = sum(
        len(set(seq)) > 1 and None not in seq for seq in report['thermal_millidegrees'].values())
print(json.dumps(report,indent=2,sort_keys=True))
if not report.get('release') or report['panic'] or not report['end']:
    raise SystemExit("Missing boot evidence, kernel panic or no completion marker")
for key in args.expect:
    if not report.get(key):
        raise SystemExit("Missing result: "+key)
