"""Extract only aggregate metrics from a private supervised Android capture."""
import argparse
import gzip
import hashlib
import json
import re
import struct
from pathlib import Path
from chopin_thermal import DOMAINS, SOURCE_LIMITS, verified_samples

ap = argparse.ArgumentParser()
for name in ('capture', 'boot', 'image'):
    ap.add_argument(name, type=Path)
ap.add_argument('--previous-pstore', type=Path, help='exclude stale reboot evidence')
ap.add_argument('--allow-pending-return', action='store_true',
                help='record a partial trial with the unverified control boot marked false')
args = ap.parse_args()

def check(ok, reason):
    if not ok:
        raise SystemExit(reason)

def files(pattern):
    return [f.read_text(errors='replace') for f in sorted(args.capture.glob(pattern))]

boot, image = args.boot.read_bytes(), args.image.read_bytes()
check(boot[:8] == b'ANDROID!' and struct.unpack_from('<II', boot, 36) == (2048, 2), 'boot v2')
size, = struct.unpack_from('<I', boot, 8)
check(gzip.decompress(boot[2048:2048+size]) == image, 'kernel mismatch')
state = files('android-check.log')[0]
release = state.splitlines()[0]
check(re.fullmatch(r'6\.18\.\d+-android17-6[-a-z0-9.]*', release) and
      ('Linux version '+release+' ').encode() in image, 'unexpected release')
attempted = files('hals*.log')
snap = [s for s in attempted if s.strip()]
check(len(snap) >= 2 and all(s.startswith(release+'\nEnforcing\n') for s in snap), 'need samples')
ts = [float(s.splitlines()[2].split()[0]) for s in snap]
check(all(a < b for a,b in zip(ts,ts[1:])), 'sample order')
pids = [re.search(r'^sf_pid=(\d+) system_pid=(\d+)$', s, re.M) for s in snap]
hal = '\n'.join(files('haltemp*.log'))
watch = files('heat.log')[0]
points = re.findall(r'^(lvts-[a-z0-9]+) (-?\d+)$', watch, re.M)
check({n for n,_ in points} == {'lvts-'+n for _,_,ns in DOMAINS.values() for n in ns}, 'sensor set')
temp = [int(v) for _,v in points]
fb = files('frames.log')[0]
returned = 'boot complete _b 1 4.14.' in files('events.txt')[0]
check(returned or args.allow_pending_return, 'no return to control boot')
logs = '\n'.join(files('boot*.log') + files('state*.log') + files('manual.log'))
crash = '\n'.join(files('crash*.log'))
shutdown = '\n'.join(files('pstore/dmesg-ramoops-*'))
stale = bool(args.previous_pstore and shutdown and
             args.previous_pstore.read_text(errors='replace') == shutdown)
if stale:
    shutdown = ''
report = dict(
    checkpoint_reboot_observed="init: Received sys.powerctl='reboot,Checkpoint commit failed'" in shutdown,
    kernel=release, boot_sha256=hashlib.sha256(boot).hexdigest(),
    image_sha256=hashlib.sha256(image).hexdigest(), selinux='Enforcing',
    adb_and_su_root=len(re.findall(r'^uid=0\(root\)', state, re.M)) == 2,
    empty_snapshots=len(attempted)-len(snap), uptime_seconds=ts, same_sf_system_server=bool(all(pids) and len({m.groups() for m in pids}) == 1),
    thermal_service_registered='Service android.hardware.thermal.IThermal/default: found' in hal,
    framework_thermal_ready_observed='HAL Ready: true' in hal,
    thermal_samples=len(temp), temperature_mC=[min(temp),max(temp)],
    hot_stop='hot' in watch.splitlines(),
    charging_extension_wait_observed='Waited one second for vendor.lineage.health.IChargingControl' in hal,
    framebuffer_sampled_colors=[int(x) for x in re.findall(r'sampled_colors (\d+)',fb)],
    framebuffer_changed='different True' in fb, panel_verified=False,
    boot_completed_observed=any('sys.boot_completed=1' in s.splitlines() for s in snap),
    framework_zone_count=len(set(re.findall(r'Temperature\{[^}]*mName=(lvts-[a-z0-9]+),',hal))),
    enable_screen_requested='boot_progress_enable_screen(' in logs,
    standard_health_registered_observed='Service android.hardware.health.IHealth/default: found' in logs,
    hci_initialization_error='hci_hal_impl_android.cc' in crash,
    camera_allocator_error='mtkcam/utils/gralloc' in crash,
    control_boot_completed_observed=returned)
if files('concurrent-eight.log'):
    guest = files('concurrent-eight.log')[0].splitlines()
    start, finish = [files('concurrent-'+s+'.log')[0].splitlines() for s in ('before','after')]
    checkpoint = files('stack/pm-ident-after.log')[0].splitlines()
    check(start[1:] == finish[1:] and checkpoint[1:3] == start[1:3] and
          len(set(start[1:3])) == 2 and all(re.fullmatch(r'[1-9]\d* [1-9]\d*', x)
                                         for x in start[1:3]) and
          start.count('anon_inode:kvm-vcpu') >= 2 and 'anon_inode:kvm-vm' in start,
          'hosted VM or container changed during sibling guest')
    span = [float(x[0].split()[0]) for x in (checkpoint, start, finish)]
    check(span[0] <= span[1] < span[2] and span[2]-span[1] < 10,
          'invalid sibling guest times')
    check(guest[:6] == ['Image: OK','linux: OK','ram.gz: OK','virt.dtb: OK',release,'Enforcing']
          and re.fullmatch(r'KVM max_vcpus=\d+ requested=8', guest[6])
          and all(x in guest for x in ('GUEST_CPU_TIMER_MASK=ff',
              'GUEST_AFFINITY_PASS cpus=8 parent=0 child=7',
              'GUEST_TIMER_FORK_42_PASS 6.18.67+', 'guest PSCI shutdown')),
          'incomplete second KVM guest')
    report['concurrent_eight_vcpu_guest'] = dict(vcpus=8, window_s=span[1:],
        host_processes_unchanged=True, all_guest_timers=True, psci_shutdown=True)
if files('panel-before.txt'):
    points = []
    processes = []
    for phase in ('before','awake','sleep','after'):
        data = files('panel-'+phase+'.txt')[0].splitlines()
        check(len(data) >= 8 and all(x.isdigit() for x in data[6:8]), 'partial panel state')
        processes.append(data[6:8])
        state = data[2].split('=')[-1]
        mapper = re.search(r'Touch Input Mapper \(mode - (DIRECT|DISABLED)\)', data[5])
        check(state in ('ON', 'OFF', 'DOZE', 'DOZE_SUSPEND') and mapper, 'unexpected panel status')
        point = dict(uptime_s=float(data[0].split()[0]), state=state, mapper=mapper[1],
                     framebuffer_blank=int(data[4]), android_level=float(data[3].split('=')[-1]))
        if len(data) >= 10:
            point.update(maximum=int(data[8].split('=')[1]), hardware=int(data[9].split('=')[1]),
                         sysfs_leds='u:object_r:sysfs_leds:s0' in data)
        points.append(point)
    report['panel_cycle'] = points
    subset = [points[i] for i in (0,1,3)]
    report['panel_framework_transition'] = bool(
        all(a['uptime_s'] < b['uptime_s'] for a,b in zip(points, points[1:])) and
        [x['state'] for x in subset] == ['OFF','ON','OFF'] and
        [x['mapper'] for x in subset] == ['DISABLED','DIRECT','DISABLED'] and
        all(x == processes[0] for x in processes))
    if any('hardware' in x for x in points):
        changes = re.findall(r'chopin brightness requested=(\d+) verified=(\d+)',
                             ''.join(files('panel-levels.log')))
        report['brightness_writes_verified'] = sum(a == b for a,b in changes)
        report['brightness_register_transition'] = bool(
            report['panel_framework_transition'] and
            all(x.get('maximum') == 1266 and x['sysfs_leds'] for x in points) and
            subset[0]['hardware'] == subset[2]['hardware'] == 0 and
            0 < subset[1]['hardware'] <= 1266 and ('0','0') in changes and
            (str(subset[1]['hardware']),)*2 in changes)
if files('native8.log'):
    run = files('native8.log')[0].splitlines()
    report['standalone_eight_vcpu_guest'] = all(marker in run for marker in (
        'Image: OK', 'linux: OK', 'ram.gz: OK', 'virt.dtb: OK', release, 'Enforcing',
        'GUEST_CPU_TIMER_MASK=ff', 'GUEST_AFFINITY_PASS cpus=8 parent=0 child=7',
        'GUEST_TIMER_FORK_42_PASS 6.18.67+', 'guest PSCI shutdown'))
    report['later_framebuffer_changed'] = any(
        'different True' in x for x in files('lateframes.log'))
    report['window_manager_boot_animation_done'] = any(
        'wm_boot_animation_done(' in x for x in files('late*.log'))
if files('fallback.log'):
    report['next_boot_b_verified'] = 'NEXT_B_VERIFIED' in files('fallback.log')[0].splitlines()
if files('finished.log'):
    final = files('finished.log')[0]
    status = final.splitlines()
    report['framework_boot_complete'] = (status[:2] == ['1','1'] and report['boot_completed_observed'])
    report['launcher_process'] = len(status)>4 and status[4].isdigit()
    report['systemui_process'] = len(status)>3 and status[3].isdigit()
    report['launcher_focused_app'] = bool(re.search(
        r'mFocusedApp=ActivityRecord.*com[.]google[.]android[.]apps[.]nexuslauncher/', final))
    report['slot_a_boot_b_next_both_marked_successful'] = (
        len(status)>5 and status[5]=='_a' and report.get('next_boot_b_verified',False) and
        len(re.findall(r'Parcel\(\s*00000000 00000001 ', final)) == 3)
if files("wdt.log"):
    initial = files("wdt.log")[0]
    report["watchdog_fd_confirmed"] = ("boot=1 wdt=running" in initial and
                                        "-> /dev/watchdog" in initial)
    report["ddp_pq_not_started"] = all('init.svc.pq-2-2=' in s.splitlines() for s in snap)
    if files("groups.log"):
        groups = files("groups.log")[0].splitlines()
        if len(groups) >= 4 and groups[1] == "1":
            report["later_boot_complete_uptime_s"] = float(groups[0].split()[0])
            report["cpu_cgroup_v1"] = any(' /dev/cpuctl cgroup ' in s for s in groups)
            report["memory_pids_cgroup_v2"] = {'memory','pids'} <= set(groups[2].split())
    report["watchdog_last_check_observed"] = any(
        "boot=1 wdt=running" in s and "-> /dev/watchdog" in s for s in files("wdt-end.log"))
if args.previous_pstore:
    report["stale_pstore"] = stale
    report["shell_reboot_requested"] = "init: Received sys.powerctl='reboot,shell'" in shutdown
    report["shell_reboot_logged"] = "Restarting system with command 'shell'" in shutdown
    report["shutdown_stop_reason_error"] = "f2fs_commit_super fails to record stop_reason" in shutdown
    report["shutdown_ioctl_seen"] = "Invoking F2FS_IOC_SHUTDOWN" in shutdown
    if stale:
        # The preceding boot's console cannot establish a reboot reason.
        for key in ("shell_reboot_requested", "shell_reboot_logged", "shutdown_stop_reason_error",
                    "shutdown_ioctl_seen", "checkpoint_reboot_observed"):
            report[key] = None
if files("ticks.log"):
    first = files("wdt.log")[0].splitlines()
    last = files("wdt-end.log")[0].splitlines()
    if len(last) >= 4 and len(first) >= 4:
        report['watchdog_same_process'] = first[2].isdigit() and first[2] == last[2]
        report['cpu_wake_lock_seen_twice'] = all('chopin-lab' in v for v in (first, last))
        report['suspend_success_count'] = int(last[-1]) if last[-1].isdigit() else None
        report['usb_last_uptime_s'] = float(files('end.log')[0].splitlines()[-2].split()[0])
if files('scan-*.log'):
    from scan_metrics import read_bus, read_pipes
    from link_metrics import summarize, compare, read_masks, decode
    report['display_path_samples'] = []
    for capture in files('scan-*.log'):
        rows = capture.splitlines()
        if len(rows) < 7 or rows[:2] != [release, '_a']:
            continue
        scan = re.fullmatch(
            r'power=1 isolated=0 pins=(\d+) gates=15 dsi=(\d+) mode=1 height=2400 samples=100 '
            r'left=7,1,4352,(\d+),(\d+) right=7,1,4352,(\d+),(\d+)', rows[6])
        stream = re.search(r'chopin stream initial=0 start=1 busy=1 hs=1 wc=1080 '
                           r'states=[a-f0-9]+ video=(\d+)', capture)
        if not scan or not stream or not rows[4].isdigit() or not re.fullmatch('[a-f0-9]{2}', rows[5]):
            continue
        pins, en, left, lw, right, rw = map(int, scan.groups())
        moving = min(left, right) > 10 and min(lw, rw, int(stream[1])) >= 1
        report['display_path_samples'].append(dict(
            uptime_s=float(rows[3].split()[0]), boot_completed=rows[2] == '1',
            suspend_count=int(rows[4]), reset_state=rows[5], pins=pins, dsi_en_bit=en,
            rdma_changes=[left, right], line_wraps=[lw, rw], video_samples=int(stream[1]),
            both_moving=moving))
        details = read_pipes(capture)
        if link := decode(capture):
            report['display_path_samples'][-1]['dsc_irq'] = link[0]['irq']
            report['display_path_samples'][-1]['link_transfers_observed'] = all(
                link[1][name][2] > 0 for name in (
                    'rdma0_in', 'rdma1_in', 'dsc_in0', 'dsc_in1', 'dsc_out', 'dsi0_in'))
        if bus := read_bus(capture):
            report['display_path_samples'][-1]['display_bus'] = bus[-1]
            times = re.findall(r'\[\s*(\d+\.\d+)\] chopin (?:fetch pipe=|bus initial=0 |'
                               r'stream initial=0 |pipe=)', capture)
            report['display_path_samples'][-1]['bus_and_pipe_same_sample'] = (
                len(times) == 6 and max(map(float, times))-min(map(float, times)) < .05)
        policy = re.search(r'chopin ovl initial=0 apply=0 diff=([0-9a-f]+)/([0-9a-f]+)', capture)
        if policy:
            report['display_path_samples'][-1]['ovl_policy_diff'] = [
                int(part, 16) for part in policy.groups()]
        rdma = re.search(r'chopin rdma initial=0 apply=0 diff=([0-9a-f]+)/([0-9a-f]+)', capture)
        if rdma:
            report['display_path_samples'][-1]['rdma_policy_diff'] = [
                int(part, 16) for part in rdma.groups()]
        if [x['pipe'] for x in details] == [0, 1]:
            report['display_path_samples'][-1]['counters'] = details
            if bus:
                # Underflow bits are sticky: separate coverage from error-free operation.
                report['display_path_samples'][-1]['sweeping'] = all(
                    p['maximum'] >= 2300 and p['minimum'] < 200 and
                    p['output_changes'] >= 50 and not p['invalid'] for p in details)
    report['display_path_samples'].sort(key=lambda sample: sample['uptime_s'])
    if load := files('buffer.log'):
        content = load[0].splitlines()
        check(content[1:-1] == [f'buffer round={i} bytes=268435456 verified=1'
                                for i in (1,2,3)], 'incomplete host memory check')
        start, end = [float(line.split()[0]) for line in (content[0],content[-1])]
        during = [s for s in report['display_path_samples'] if start < s['uptime_s'] < end]
        check(0 < end-start < 10, 'unexpected memory test duration')
        report['host_buffer_load'] = dict(rounds=3, bytes_per_round=268435456,
            window_s=[start,end], scans=len(during),
            both_pipes_moving=sum(s.get('sweeping',False) for s in during),
            valid_link_samples=sum(s.get('link_transfers_observed',False) for s in during))
    if any('rdma_policy_diff' in x for x in report['display_path_samples']):
        report['rdma_policy_samples'] = sum(
            'rdma_policy_diff' in x for x in report['display_path_samples'])
        report['rdma_policy_held'] = all(
            x.get('rdma_policy_diff') == [0,0] and x.get('ovl_policy_diff') == [0,0]
            for x in report['display_path_samples'])
    if any('counters' in s for s in report['display_path_samples']):
        for s in report['display_path_samples']:
            paths = s.get('counters', [])
            s['full_height_observed'] = (len(paths) == 2 and all(
                p['maximum'] >= 2300 and p['minimum'] < 200 and not p['invalid'] and
                not p['ovl_underflow'] and not p['rdma_underflow'] and not p['rdma_eof_abnormal']
                for p in paths))
    complete = [s for s in report['display_path_samples'] if s['boot_completed'] and
                s['both_moving'] and s.get('full_height_observed', True)]
    report['lk_video_across_suspend'] = bool(len(complete) >= 2 and
        complete[0]['uptime_s'] < complete[-1]['uptime_s'] and
        complete[-1]['suspend_count'] > complete[0]['suspend_count'] and
        report.get('suspend_success_count') == complete[-1]['suspend_count'])
    if files('scan-series.txt'):
        series = files('scan-series.txt')[0].split('sample up=')[1:]
        if links := summarize(series):
            report['links'] = links
        masks = [m for x in series + files('scan-*.log') if (m := read_masks(x))]
        if masks:
            corner_samples = [match.groups() for x in series + files('scan-*.log')
                              if (match := re.search(r'^corners owned=([01]) verified=([01])$', x, re.M))]
            if corner_samples:
                handoff = [match.groups() for x in series + files('scan-*.log')
                           if (match := re.search(r'^corner-step=([a-z_]+) windows=(\d+)$', x, re.M))]
                if handoff:
                    check(len(set(handoff)) == 1 and len(handoff) == len(corner_samples),
                          'inconsistent corner diagnostics')
                    report['corner_step'] = handoff[0][0]
                    report['corner_window_reads'] = int(handoff[0][1])
                if source := files('corner-source.log'):
                    live = source[0].splitlines()
                    report['corner_allocator_present'] = 'bound' in live
                    report['corner_source_verified'] = bool(len(live) >= 3 and
                        [s.split()[0] for s in live[:2]] == [
                        '745c4356e3fcf92b8a8432fd3762411d0e0e7f4392d81136197a6579a8b84860',
                        'c20961a0de253cac25213a92419e6382e89256d0dca33f783d47d09c2021698f'])
                report['corner_samples'] = len(corner_samples)
                report['corner_buffers_verified'] = bool(
                    len(corner_samples) == len(masks) == len(series) + len(files('scan-*.log')) and
                    all(state == ('1','1') for state in corner_samples) and
                    all(not m['applied'] and all(p['enabled'] and p['config'] == 0x146 and
                        p['initial'] == 0x146 and p['pattern_length'] == size
                        for p,size in zip(m['pipes'],(2099,3388))) for m in masks))
            report['postmask_windows'] = len(masks)
            report['postmask_initial'] = masks[0]
            report['postmask_final'] = masks[-1]
            report['postmask_irq_values'] = sorted({p['irq'] for m in masks for p in m['pipes']})
            report['postmask_relay_verified'] = bool(
                len(masks) == len(series)+len(files('scan-*.log')) and
                all(m['applied'] and all(p['enabled'] and p['dram_mode'] and
                    p['width'] == 540 and p['height'] == 2400 and
                    p['relay'] and p['initial'] ^ p['config'] == 1 for p in m['pipes'])
                    for m in masks))
        if any('chopin bus initial=' in row for row in series):
            trace = []
            for row in series:
                # dmesg tail may retain an earlier pair if rate limited.
                # Match bus, stream and OVL measurements within a single read.
                times = re.findall(r'\[\s*(\d+\.\d+)\] chopin (?:fetch pipe=|bus initial=0 |'
                                   r'stream initial=0 |pipe=)', row)
                if len(times) != 6 or max(map(float, times))-min(map(float, times)) >= .05:
                    continue
                for snap in read_bus(row):
                    paths = read_pipes(row)
                    if [p['pipe'] for p in paths] != [0, 1]:
                        continue
                    trace.append(dict(uptime_s=float(row.split()[0]), **snap,
                        maximum_lines=[p['maximum'] for p in paths],
                        sweeping=all(p['maximum'] >= 2300 and p['minimum'] < 200 and
                                     p['output_changes'] >= 50 and not p['invalid'] for p in paths)))
            report['boot_bus_trace'] = trace
            if 'links' in report:
                report['link_comparison'] = compare(report)
            if trace:
                bus_samples = trace + [s['display_bus'] for s in report['display_path_samples']
                                       if 'display_bus' in s]
                mode = trace[0]['mode']
                report['bus_sample_count'] = len(bus_samples)
                report['bus_mode'] = mode
                report['bus_config_consistent'] = bool(
                    len(trace) >= 15 and mode in (1, 2) and
                    len(trace) == len(series) and
                    len(bus_samples) == len(series) + len(report['display_path_samples']) and
                    all(not x['initial'] and x['mode'] == mode and
                        x['emi_mask'] == 0xc0000 and x['sodi_mask'] == 0xf000 and
                        all(p['weight'] == (7 if mode == 2 else 0) and p['limit'] == 0x3f3f
                            for p in x['ports']) for x in bus_samples))
                if mode == 2:
                    report['bus_initial_write_log_seen'] = (
                        ''.join(files('bus-startup.log')).count('chopin bus readback mode=2 ok=1') == 1)
                stalled = [x for x in trace if x['dsi_buffer_underrun'] and
                           x['dsi_input_unfinished'] and max(x['maximum_lines']) <= 64 and
                           all(p['valid'] >= 90 and p['ready'] <= 5 for p in x['ports'])]
                report['first_downstream_stall_s'] = stalled[0]['uptime_s'] if stalled else None
                report['downstream_stalls_observed'] = len(stalled)
                late = [s for s in report['display_path_samples'] if s['uptime_s'] > 85]
                report['sweeps_after_boot'] = sum(s.get('sweeping', False) for s in late)
                report['sweep_checks_after_boot'] = len(late)
                if 'links' in report:
                    report['full_scan_no_link_error'] = bool(
                        len(trace) == len(series) == len(report['links']['samples']) and
                        len(trace) >= 15 and late and
                        all(s['sweeping'] and not s['dsi_buffer_underrun']
                            and not s['dsi_input_unfinished'] for s in trace) and
                        all(x['dsc_irq'] == 1 for x in report['links']['samples']) and
                        all(s.get('sweeping') and s.get('dsc_irq') == 1 and
                            s.get('link_transfers_observed') and s.get('full_height_observed') and
                            'display_bus' in s and not s['display_bus']['dsi_buffer_underrun'] and
                            not s['display_bus']['dsi_input_unfinished']
                            for s in report['display_path_samples']))
                if log := files('video-check.log'):
                    check(log[0].count('chopin video check begin') == 1 and
                          log[0].count('chopin video check done') == 1, 'video work incomplete')
                    m = re.findall(r'\[\s*(\d+\.\d+)\] chopin video retry idle=(\d) active=(\d)', log[0])
                    report['video_retry_count'] = len(m)
                    report['video_restore_error'] = 'video mode restore failed' in log[0]
                    ctl = re.search(r'chopin video skip mode=([0-9a-f]+) start=([0-9a-f]+) '
                                    r'ctrl=([0-9a-f]+) irq=([0-9a-f]+)', log[0])
                    if ctl:
                        report['video_skip_registers_hex'] = dict(zip(
                            ('mode', 'start', 'control', 'irq_masked'), ctl.groups()))
                    for reason in ('pipe=', 'power', 'porch', 'changed'):
                        if 'chopin video skip '+reason in log[0]:
                            report['video_skip_reason'] = reason.rstrip('=')
                    strobe = re.search(r'chopin video state handoff=([0-9a-f]+) start=([0-9a-f]+) '
                                       r'cmd_done=([01])', log[0])
                    if strobe:
                        report.update(video_lk_start_hex=strobe[1], video_stall_start_hex=strobe[2],
                                      video_cmd_done=strobe[3]=='1')
                    resumed = re.search(r'chopin video resumed start=([0-9a-f]+)', log[0])
                    if resumed:
                        report['video_resumed_start_hex'] = resumed[1]
                    if m:
                        (t, idle, active), = m
                        check(float(t) > 0 and int(idle) <= 1 and int(active) <= 1,
                              'invalid video reset evidence')
                        pre = [x for x in trace if x['uptime_s'] < float(t) and
                               x['dsi_buffer_underrun'] and x['sweeping']]
                        after = [x for x in trace if x['uptime_s'] > float(t)]
                        report['sweeping_with_prior_error_before_retry_s'] = [x['uptime_s'] for x in pre]
                        report['sweeping_after_retry_s'] = [x['uptime_s'] for x in after if x['sweeping']]
                        report['sustained_full_range_after_retry'] = bool(
                            len(after) >= 5 and len(late) >= 3 and
                            all(x.get('sweeping', False) for x in after + late))
                        report.update(retry_time_s=float(t), video_idle=idle=='1',
                                      video_active=active=='1',
                                      sweeps_after_retry=sum(x['sweeping'] for x in after))
        if any('camera state=' in row for row in series):
            report['boot_camera_stopped_samples'] = sum(
                'camera state=stopped' in row.splitlines() for row in series)
            report['boot_camera_unset_samples'] = sum(
                'camera state=' in row.splitlines() for row in series)
        if any('chopin rdma initial=' in row for row in series):
            report['rdma_policy_boot_matches'] = sum(
                'chopin rdma initial=0 apply=0 diff=0/0' in row for row in series)
        clean = []
        for row in series:
            t = re.match(r'(\d+\.\d+) blank=(\d+) boot=(\d*) cpu=', row)
            pipes = read_pipes(row)
            if not t or [x['pipe'] for x in pipes] != [0, 1]:
                continue
            good = all(p['output_changes'] > 10 and p['maximum'] > 2300 and
                       not p['invalid'] and not p['rdma_eof_abnormal'] and
                       not p['rdma_underflow'] and not p['ovl_underflow'] for p in pipes)
            clean.append((float(t[1]), good, t[3] == '1'))
        report['boot_display_samples'] = len(series)
        report['boot_display_checked'] = len(clean)
        report['boot_display_full_range'] = sum(v for _,v,_ in clean)
        if clean:
            report['boot_display_window_s'] = [clean[0][0], clean[-1][0]]
            report['boot_display_first_bad_s'] = next((t for t,v,_ in clean if not v), None)
    if camera := files('camera-once.log'):
        before = files('camera-pre.log')[0].splitlines()
        after = files('camera-post.log')[0].splitlines()
        start = float(camera[0].split()[0])
        check(before[1:] == ['    class main', '    disabled', '    oneshot', 'status=',
                            'absent', '0', '1'] and after[4:] == ['status=stopped', 'absent', '1', '1']
              and camera[0].splitlines()[1] == 'running'
              and report['boot_display_window_s'][1] < float(before[0].split()[0])
              < start < float(after[0].split()[0]), 'camera control order')
        report.update(camera_request_s=start, camera_oneshot_stopped=True)
    report['additional_sleeps'] = []
    for label in ('cycle-2', 'cycle-3', 'idle'):
        log = ''.join(files(label+'/pm-return.log'))
        m = re.search(r'armed_ms=5000 uptime_ms=(\d+) before=(\d+)\n'
                      r'freeze_bytes=6 errno=0 after=(\d+) elapsed_ms=(\d+) awake_ms=(\d+) fired=(\d+)\nrc=(\d+)', log)
        if m:
            t, prev, new, elapsed, awake, fired, rc = map(int, m.groups())
            report['additional_sleeps'].append(dict(
                label=label, start_ms=t, count_delta=new-prev, elapsed_ms=elapsed, awake_ms=awake,
                timer_fired=bool(fired), timer_check_passed=rc == 0,
                memory_result_recorded=bool(files(label+'/memory-result.json'))))
if files('pmu.log'):
    pmu = files('pmu.log')[0].splitlines()
    check(pmu[:4] == [release, '_a', 'Enforcing', '0-7'], 'wrong PMU environment')
    report['guest_pmu_per_core'] = (pmu[4:] == [
        f'PMU cpu={i} advanced=1 stopped=1' for i in range(8)
    ] + ['PMU_PASS cpus=8', 'rc=0'])
    if files('post/pmu.log') and files('pm-after.log'):
        report['guest_pmu_after_pm'] = (report['guest_pmu_per_core'] and
            files('post/pmu.log')[0].splitlines() == pmu and
            (args.capture/'post/pmu.log').stat().st_mtime_ns >
            (args.capture/'pm-after.log').stat().st_mtime_ns)
if report['hot_stop'] and files('stack/kvm-fds.log'):
    fds = files('stack/kvm-fds.log')[0]
    cpus = sorted({int(v) for v in re.findall(r"anon_inode:kvm-vcpu:(\d+)", fds)})
    vm = ''.join(files('stack/vm-test.log')).splitlines()
    container = ''.join(files('stack/ds-concurrent.log')).splitlines()
    pause = ''.join(files('stack/pause.json')).strip()
    report['before_thermal_stop'] = {
        'kvm_fds': '/dev/kvm' in fds and 'anon_inode:kvm-vm' in fds and cpus == [0, 1],
        'vm_workload': vm[1:3] == ['kvm-check.bin: OK', '42'],
        'container_workload': container[:3] == [release, 'ds-check.bin: OK', '42'],
        'network_receipt_present': bool(''.join(files('stack/net.json')).strip()),
        'pm_attempted': bool(files('pm-before.log')),
    }
    if pause:
        try:
            state = json.loads(pause)
        except json.JSONDecodeError:
            state = {}
        report['before_thermal_stop']['vm_pause_resume'] = (
            all(state.get(k) is True for k in ('suspended', 'resumed', 'same_crosvm', 'container_hash'))
            and state.get('container_compute') == 42)
if files('pm-return.log'):
    report['android_rtc_s2idle'] = False
    result = files('pm-return.log')[0]
    pm = '\n'.join(files('pm-kernel.log') + files('pm-fail.log'))
    report['alarmtimer_veto'] = 'alarmtimer.' in pm and 'last_failed_errno -16' in pm
    report['alarmtimer_retried'] = 'alarmtimer busy, retry once' in result
    report['usb_suspend_busy'] = ('ip sleep failed' in pm and
        'last_failed_dev 11201000.mtu3_0' in pm and 'last_failed_errno -16' in pm and
        'freeze_bytes=-1 errno=16' in result)
    report['usb_retention_path'] = ('chopin s2idle USB2 clocks retained' in pm and
                                    'chopin s2idle USB2 restoring gadget' in pm)
    if events := files('events.txt'):
        after_adb = events[0].partition('6.18 ADB online')[2].split('adb back')[0]
        report['usb_reenumerated_before_control'] = bool(re.search(
            r'absent\n\S+ 0e8d:201c\n\S+ absent', after_adb))
    pair = [files('pm-' + point + '.log')[0].splitlines() for point in ('before', 'after')]
    check(all(x[:3] == [release, '_a', '1'] and x[6] == 'chopin-wfi' for x in pair),
          'PM capture mismatch')
    first_pm, last_pm = pair
    delta = int(last_pm[5]) - int(first_pm[5])
    pids_match = (all(x.isdigit() for x in first_pm[-3:]) and first_pm[-3:] == last_pm[-3:])
    counters = [{int(k): int(v) for k, v in re.findall(r'^cpu([0-7]) (\d+)$',
                 '\n'.join(sample), re.M)} for sample in pair]
    check(all(len(x) == 8 for x in counters), 'need s2idle counters from all CPUs')
    entries = [counters[1][cpu] - counters[0][cpu] for cpu in range(8)]
    report.update(android_pm_service_pids_stable=pids_match, android_pm_delta=delta,
                  android_pm_idle_entries=entries)
    if 'limits lvts_mC=84000 battery_dC=430' in ''.join(files('guard-start.log')).splitlines():
        report['supervised_stop_mC'] = 84000
        report['battery_stop_dC'] = 430
    if traces := files('thresholds-*.log'):
        from chopin_thermal import hal_config
        expected = {s['Name']: s['HotThreshold'] for s in hal_config(late_warnings=True)['Sensors']}
        expected['battery'] = ['NaN']*3 + [50, 55, 59, 60]
        times = []
        starting = []
        for trace in traces:
            if ('HAL Ready: false' in trace and not trace.splitlines()[2]
                    and 'TemperatureThreshold' not in trace):
                starting.append(float(trace.split()[0]))
                continue
            pairs = re.findall(r'TemperatureThreshold\{mType=-?\d+, mName=([\w-]+), '
                               r'mHotThrottlingThresholds=\[([^]]+)\]', trace)
            values = {key: [float(v) if v != 'NaN' else v for v in val.split(', ')]
                      for key, val in pairs}
            check(len(pairs) == 18 and values == expected and 'IsStatusOverride: false' in trace,
                  'late LVTS warning profile not verified')
            times.append(float(trace.split()[0]))
        check(times and (not starting or max(starting) < min(times)), 'thermal service not ready')
        if starting:
            report['thermal_hal_starting_s'] = sorted(starting)
        report.update(thermal_hal_sample_s=sorted(times), lvts_thresholds_verified=17,
                      lvts_hot_C=expected['lvts-big0'][1:], battery_hot_C=expected['battery'][3:])
        if burst := files('burst.log'):
            begin, end = [float(x.split()[1]) for x in
                          (burst[0].splitlines()[0], burst[0].splitlines()[-1])]
            rows = re.findall(r'^17 (\d+) (\d+)$', burst[0], re.M)
            check(6 <= end-begin < 12 and len(rows) == 25 and
                  burst[0].splitlines().count('exit 124') == 8, 'missing bounded load')
            live = []
            for snap in files('load-*.log'):
                # The parallel capture includes pre-launch and cooldown snapshots.
                if not begin <= float(snap.split()[0]) < begin+6:
                    continue
                points = re.findall(r'Temperature\{mValue=([\d.]+), mType=-?\d+, '
                                    r'mName=(lvts-[\w-]+), mStatus=(\d+)', snap)
                check(len(points) == 34 and {p[1] for p in points[-17:]} ==
                      set(expected)-{'battery'}, 'load sensor set')
                live.extend((float(v), int(status)) for v, _, status in points[-17:])
            check(len(live) >= 17*4, 'too few live load snapshots')
            report['bounded_load'] = dict(
                hal_snapshots=len(live)//17,
                workers_timed_out_as_planned=8, sample_window_s=[begin, end],
                peak_mC=max(int(t) for t, _ in rows), peak_battery_dC=max(int(b) for _, b in rows),
                hal_peak_C=round(max(v for v, _ in live), 3),
                hal_observations_65_to_below_71=sum(65 <= v < 71 for v, _ in live),
                hal_status_zero_65_to_below_71=sum(65 <= v < 71 and not s for v, s in live))
    if guard := (files('guard-full.log') or files('guard-end.log')):
        if SOURCE_LIMITS in ''.join(files('guard-start.log')).splitlines():
            rows = verified_samples(guard[0])
            temps = [r[:3] for r in rows]
            report.update(supervised_stop_mC=84000, battery_stop_dC=500, powered_stop_dC=450,
                          discharge_limit_samples=sum(r[3] == 500 for r in rows),
                          powered_limit_samples=sum(r[3] == 450 for r in rows))
        else:
            temps = re.findall(r'^(\d+\.\d+) (\d+) (\d+)$', guard[0], re.M)
        if temps:
            report['on_device_guard_samples'] = len(temps)
            report['guard_sample_source'] = 'full' if files('guard-full.log') else 'before_reboot'
            report['on_device_guard_peak_mC'] = max(int(x[1]) for x in temps)
            report['on_device_guard_peak_battery_dC'] = max(int(x[2]) for x in temps)
            if traces:
                # Counts only. Sampling a maximum cannot reconstruct per-sensor HAL hysteresis.
                report['peak_samples_at_or_above_C'] = {
                    str(c): sum(int(t) >= c*1000 for _, t, _ in temps)
                    for c in (65, 70, 71, 73, 75)}
            report['on_device_guard_spans_pm'] = (float(temps[0][0]) < float(first_pm[3].split()[0])
                and float(temps[-1][0]) > float(last_pm[3].split()[0]) and 'stop ' not in guard[0])
    if files('extended.log'):
        report['extended_window_completed'] = (report.get('usb_last_uptime_s', 0) >= 360 and
            'timeout_period 420' in files('extended.log')[0] and report.get('watchdog_same_process', False))
        report['network_receipt_present'] = bool(''.join(files('stack/net.json')).strip())
    states = [x[7] for x in pair]
    if all(re.fullmatch(r'[0-9a-f]{2}', s) for s in states):
        report['touch_pm_states'] = states
    rtc = [re.search(r'^\s*\d+:\s+([0-9 ]+)\s+mt6358-irq\s+64\s+\w+\s+mt6397-rtc\b',
                     '\n'.join(x), re.M) for x in pair]
    if all(rtc):
        a, b = [sum(map(int, m[1].split())) for m in rtc]
        report['android_pm_rtc_irq_delta'] = b - a
    match = re.search(r'armed_ms=5000 uptime_ms=(\d+) before=(\d+)\n'
                      r'freeze_bytes=6 errno=0 after=(\d+) elapsed_ms=(\d+) awake_ms=(\d+) fired=1\n'
                      r'rc=0\b', result)
    if match:
        start, prev, new, elapsed, awake = map(int, match.groups())
        report.update(android_pm_return_ms=elapsed, android_pm_awake_ms=awake)
        report['android_rtc_s2idle'] = bool(
            'PM: suspend entry (s2idle)' in pm and 'PM: suspend exit' in pm and
            re.search(r'pm_system_irq_wakeup: \d+ triggered mt6358-irq', pm) and
            int(first_pm[5]) == prev and new == int(last_pm[5]) and delta == 1 and
            float(first_pm[3].split()[0])*1000 <= start < float(last_pm[3].split()[0])*1000 and
            elapsed - awake > 3000 and elapsed < 6500 and pids_match and min(entries) > 0 and
            report.get('android_pm_rtc_irq_delta', 0) > 0)
if (not files('pm-before.log') and files('guard-full.log')
        and SOURCE_LIMITS in ''.join(files('guard-start.log')).splitlines()):
    samples = verified_samples(files('guard-full.log')[0])
    report.update(supervised_stop_mC=84000, battery_stop_dC=500, powered_stop_dC=450,
                  guard_sample_source='full', on_device_guard_samples=len(samples),
                  on_device_guard_peak_mC=max(s[1] for s in samples),
                  on_device_guard_peak_battery_dC=max(s[2] for s in samples),
                  discharge_limit_samples=sum(s[3] == 500 for s in samples),
                  powered_limit_samples=sum(s[3] == 450 for s in samples),
                  maximum_temperature_gap_s=round(max((b[0]-a[0] for a,b in
                      zip(samples,samples[1:])), default=0), 2))
if files("pmic.log"):
    def key_counts(log, irq):
        lines = [line.split("mt6358-irq", 1)[0] for line in log.splitlines()
                 if re.search(r'mt6358-irq\s+' + str(irq) + r'\s+.*mtk-pmic-keys', line)]
        return [sum(map(int, line.split(':',1)[1].split())) for line in lines]
    keylog = files('pmic.log')[0]
    press, release_irq = (key_counts(keylog, n) for n in (48, 50))
    check(len(press) >= 2 and len(release_irq) >= 2, 'need both PMIC IRQs')
    report['key_irq_delta'] = [press[-1]-press[0], release_irq[-1]-release_irq[0]]
    if manual := files('key-manual.log'):
        # PowerManager.WAKE_REASON_POWER_BUTTON = 1 in the Android 17 build.
        report['physical_power_button_wake_observed'] = (
            report['key_irq_delta'] == [1,1] and
            'mLastWakeReason=1' in manual[0].splitlines() and
            'mWakefulness=Awake' in keylog)
    info = '\n'.join(files('key-android.log'))
    report['android_power_key_enabled'] = 'mtk-pmic-keys' in info and 'Enabled: true' in info
    cause = '\n'.join(files('key-wake.log'))
    report['android_doze_power_button_cycle'] = bool(
        min(report['key_irq_delta']) >= 2 and
        re.search(r'Going to sleep due to power_button.*Waking up from Dozing .*'
                  r'reason=WAKE_REASON_POWER_BUTTON', cause, re.S) and
        'mLastSleepReason=power_button' in keylog)
    report['deep_sleep_wake_verified'] = False
if files('gauge*.log'):
    series = []
    for data in files('gauge*.log'):
        reading = {key: int(x) for key,x in re.findall(
            r'^(capacity|temp|voltage_now|current_now|charge_counter|charge_full) (-?[0-9]+)$',
            data, re.M)}
        framework = {key: int(x) for key,x in re.findall(
            r'^\s*(level|scale|temperature|voltage): (-?[0-9]+)$', data, re.M)}
        series.append(dict(sysfs=reading, android=framework, present='present: true' in data))
    report['battery'] = series
    report['battery_matches'] = sum(
        len(sample['sysfs']) == 6 and len(sample['android']) == 4 and sample['present']
        and sample['android']['scale'] == 100
        and abs(sample['sysfs']['capacity'] - sample['android']['level']) <= 1
        and abs(sample['sysfs']['temp'] - sample['android']['temperature']) <= 10
        and abs(sample['sysfs']['voltage_now'] // 1000 - sample['android']['voltage']) <= 100
        and 2500 <= sample['android']['voltage'] < 4900 for sample in series)
    report['battery_label_verified'] = any(
        all(re.search(r'sysfs_batteryinfo:s0.*?/battery/' + name + r'$', capture, re.M)
            for name in ('temp','voltage_now','capacity')) for capture in files('gauge-state.txt'))
    report['battery_exact_matches'] = sum(
        len(sample['sysfs']) == 6 and len(sample['android']) == 4 and sample['present']
        and sample['android']['scale'] == 100
        and sample['sysfs']['capacity'] == sample['android']['level']
        and sample['sysfs']['temp'] == sample['android']['temperature']
        and sample['sysfs']['voltage_now'] == sample['android']['voltage'] * 1000
        and 2500 <= sample['android']['voltage'] < 4900 for sample in series)
    temps = [int(v) for v in re.findall(r'^cell_tenths (-?\d+)$', watch, re.M)]
    if temps:
        report['battery_temp_dC'] = [min(temps),max(temps)]
        report['battery_temp_count'] = len(temps)
if files("usb-power.log"):
    summary = files("usb-power.log")[0]
    trace = [int(x) for x in re.findall(r'^usb_online ([01])$', watch, re.M)]
    report["usb_online_count"] = sum(trace)
    report["usb_offline_count"] = len(trace) - sum(trace)
    report["usb_powered_android"] = sum(
        'usb_type USB' in data.splitlines() and 'usb_present 1' in data.splitlines()
        and 'usb_online 1' in data.splitlines() and 'USB powered: true' in data
        for data in files('gauge*.log'))
    report["power_manager_usb"] = ('mIsPowered=true' in summary and 'mPlugType=2' in summary)
    report["usb_label_verified"] = any(
        all(re.search(r'sysfs_power_supply:s0.*?/usb/' + name + r'$', capture, re.M)
            for name in ('type','online','present')) for capture in files('gauge-state.txt'))
    zones = re.findall(r'Temperature\{mValue=(-?[0-9.]+), mType=2, mName=battery,',summary)
    report["thermal_battery_zone"] = bool(zones)
    if zones and summary.splitlines()[-1].isdigit():
        # dumpsys thermalservice emits cached values, then live HAL readings.
        report["thermal_battery_readings_c"] = list(map(float, zones))
        delta = abs(float(zones[-1])*10 - int(summary.splitlines()[-1]))
        report["thermal_battery_delta_dC"] = round(delta, 3)
    report["usb_negotiation_verified"] = False
    report["charging_control_verified"] = False
if files('touch.log'):
    touch = files('touch.log')[0]
    check(touch.splitlines()[:2] == [release, '_a'], 'mismatched touch capture')
    kmsg = '\n'.join(files('android-kmsg.log') + files('touch-end.log'))
    spi = ''.join(files('touch-spi.log'))
    samples = re.findall(re.escape(release) +
                         r'\n_a\n1\n[^\n]+\n[./]*bus/spi/drivers/chopin-touch\n'
                         r'(\d+)\n(\d+)\n(\d+)\n', spi)
    report['touch_registered'] = (bool(samples) and 'Name="NVTCapacitiveTouchScreen"' in touch
                                  and 'mt-eint  19 Edge' in touch and 'chopin-ts' in touch)
    if samples:
        report['touch_spi_errors_timeouts_transfers'] = [list(map(int, row)) for row in samples]
        report['touch_direct_mapper_seen'] = 'Touch Input Mapper (mode - DIRECT)' in spi
        irqs = re.findall(r'^\s*\d+:\s+([\d ]+)\s+mt-eint\s+19 Edge\s+chopin-ts\s*$',
                          spi + '\n' + ''.join(files('touch-end.log')), re.M)
        report['touch_irq_counts'] = [sum(map(int, row.split())) for row in irqs]
    report['touch_android_mapper'] = bool(re.search(
        r'^\s*(?:Device )?\d+: NVTCapacitiveTouchScreen\s*$', touch, re.M))
    report['touch_10_slots_1080x2400'] = all(re.search(
        fr'ABS_MT_{name}.*min 0, max {maximum}\b', touch)
        for name, maximum in [('SLOT', 9), ('POSITION_X', 1079), ('POSITION_Y', 2399)])
    report['touch_direct'] = 'INPUT_PROP_DIRECT' in touch
    report['touch_early_log_available'] = 'chopin-ts trim=' in kmsg
    if report['touch_early_log_available']:
        report['touch_sram_verified'] = 'chopin-ts SRAM verified regions=5 bytes=97960' in kmsg
        report['touch_normal_run'] = 'chopin-ts state=a3 fw=0b/f4 grid=16x36' in kmsg
    counts = ''.join(files('touch-count.log')).strip()
    if counts.isdigit():
        report['touch_down_observed'] = int(counts) > 0
    pairs = re.fullmatch(r'touch_pairs=(\d+) dropped=(\d+) duration_ms=(\d+)',
                         ''.join(files('touch-pairs.log')).strip())
    if pairs:
        report['touch_complete_pair_observed'] = int(pairs[1]) > 0
        report['touch_pair_count'] = int(pairs[1])
        report['touch_syn_dropped'] = int(pairs[2])
        report['touch_monitor_ms'] = int(pairs[3])
if files('grants.log'):
    grants = files('grants.log')[0].splitlines()
    check(grants[:2] == [release, '_a'], 'mismatched KSU grant capture')
    report['ksu_kernel_35308'] = 'Kernel Version: 35308' in grants
    report['droidvm_root_policy'] = 'DroidVM policy_granted=1' in grants
    report['droidspaces_root_policy'] = 'DroidSpaces policy_granted=1' in grants
    report['interactive_grant_verified'] = False
if files('usb-power.log') and files('kvm-io.log') and files('vsock.log'):
    run = files('kvm-io.log')[0].splitlines()
    peer = files('vsock.log')[0].splitlines()
    check(release in run and 'Enforcing' in run, 'wrong I/O run')
    report['kvm_io_smoke'] = (all(x in run for x in (
        'VHOST /dev/vhost-net negotiation=1 errno=0',
        'VHOST /dev/vhost-vsock negotiation=1 errno=0',
        'IRQFD_SPI32_PENDING_CLEAR_PASS', 'DIRTY_LOG_REPROTECT_PASS',
        'IOEVENTFD_MATCH_DEASSIGN_PASS')) and
        [x for x in run if x.startswith("DIRTY mask=")] ==
        ["DIRTY mask="+x for x in "0202040"])
    report['vsock_both_directions'] = all(x in peer for x in (
        'VSOCK_READY', 'Image: OK', 'ram.gz: OK', 'vsock: OK',
        'VSOCK_HOST_131072_PASS', 'VSOCK_GUEST_131072_PASS', 'crosvm_exit=0 host_exit=0'))
    report['vsock_pci_ack_warnings'] = sum('invalid ack_features' in x for x in peer)
print(json.dumps(report, indent=2))
