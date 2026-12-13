"""Compare repeated supervised boots without conflating timer and display outcomes."""
import argparse
import json
from pathlib import Path

base = Path(__file__).resolve().parents[1]/'results'
parser = argparse.ArgumentParser()
parser.add_argument('rounds', type=int, nargs='+')
parser.add_argument('--variant', default='joint', choices=('joint','corners'))
opts = parser.parse_args()

def require(ok, msg):
    if not ok:
        raise SystemExit(msg)

def read(index, name):
    return json.loads((base/f'{index}-{name}.json').read_text())

def verify(index):
    android = read(index, 'android-'+opts.variant)
    network = read(index,'network')
    sleep = read(index,'dwell')
    irq = read(index,'level')
    require(all(android[k] == network[k] == sleep[k] for k in ('boot_sha256','image_sha256')),
            'mixed image reports')
    require(android['selinux'] == 'Enforcing' and not android['hot_stop'] and
            not android['stale_pstore'] and android['usb_last_uptime_s'] >= 360,
            'not a complete monitored session')
    for flag in ('boot_completed_observed','control_boot_completed_observed','shell_reboot_logged',
                 'adb_and_su_root','droidvm_root_policy','droidspaces_root_policy',
                 'same_sf_system_server','guest_pmu_after_pm','corner_source_verified',
                 'corner_allocator_present','corner_buffers_verified','full_scan_no_link_error',
                 'panel_framework_transition','brightness_register_transition',
                 'bus_config_consistent','framebuffer_changed','usb_retention_path'):
        require(android.get(flag) is True, f'round {index}: {flag}')
    require(android['postmask_irq_values'] == [7] and
            android['corner_samples'] == len(android['display_path_samples']) +
            android['boot_display_samples'] and
            android['boot_display_samples'] == android['boot_display_full_range'] and
            android['sweeps_after_boot'] == android['sweep_checks_after_boot'] >= 7,
            'display coverage or POSTMASK IRQ')
    load = android['host_buffer_load']
    require(load['rounds'] == load['both_pipes_moving'] == load['valid_link_samples'] == 3 and
            load['bytes_per_round'] == 268435456, 'incomplete memory load coverage')
    require(network['concurrent'] and network['kvm_vcpus'] == [0,1] and
            network['ds_checks'] == network['ds_passed'] == 35 and network['both_stopped'] and
            android['concurrent_eight_vcpu_guest']['all_guest_timers'], 'guest coverage')
    require(sleep['continuous_across_all_cycles'] and sleep['guest_launches']==1 and
            sleep['verified_network_rounds']==3 and len(sleep['cycles'])==3 and
            all(c['rtc_wake'] and c['all_cpus'] and c['same_guest_processes'] for c in sleep['cycles'])
            and all(c['saved_digest_pair_match'] and c['digest_verified'] for c in sleep['cycles'][1:]),
            'incomplete guest or RTC evidence')
    for phase in ('before','after'):
        for mode in ('direct','split'):
            require(irq[phase][mode]['passed'] == list(range(8)), f'IRQ {mode}/{phase}')
    return dict(round=index, boot=android['boot_sha256'], image=android['image_sha256'],
                window_reads=android.get('corner_window_reads'),
                display_checks=android['corner_samples'], uptime_s=sleep['uptime_s'],
                peak_cell_dC=android['on_device_guard_peak_battery_dC'],
                timer_matches=sum(bool(c.get('alarmtimer',{}).get('selected_test_deadline') and
                    c['alarmtimer']['rtc_programmed'] and c['alarmtimer']['rtc_fired'] and
                    c.get('trial_timer_passed',True)) for c in sleep['cycles']),
                early_wakes=[c['number'] for c in sleep['cycles'] if not c.get('trial_timer_passed',True)],
                vsock_warnings=android['vsock_pci_ack_warnings'])

require(len(set(opts.rounds)) == len(opts.rounds), 'duplicate round')
rows = [verify(i) for i in opts.rounds]
require(len({r['boot'] for r in rows}) == 1 and len({r['image'] for r in rows}) == 1,
        'not the same boot image')
print(json.dumps(rows, indent=2))
