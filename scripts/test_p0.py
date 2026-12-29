#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Host C and KMI descriptor tests. Run from the repository root."""
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory
import re
import os

drm = Path('drivers/vendor/drm/mediatek')
source = (drm / 'mtk_drm_drv.c').read_text()
idle = (drm / 'mtk_drm_lowpower.c').read_text()
assert idle.count('chopin_idle_allowed(') == 2
assert idle.count('chopin_idle_commit(') == 4
for action in ('enter', 'leave'):
    body = idle.split('int mtk_drm_vdo_mode_' + action + '_idle(', 1)[1].split('\n}', 1)[0]
    offsets = [body.index(step) for step in ('mtk_crtc_pkt_create', 'IS_ERR_OR_NULL',
               'rc = cmdq_pkt_flush', 'cmdq_pkt_destroy', '!chopin_idle_commit(rc)',
               'return rc;', 'drm_crtc_vblank_')]
    assert offsets == sorted(offsets)

with TemporaryDirectory() as tmp:
    with (Path(tmp) / 'top_functions.h').open('w') as dest:
        for name in ('top_acquire', 'top_try_drop', 'top_finish_put',
                     'mtk_drm_top_clk_disable_unprepare', 'mtk_drm_top_clk_isr_get',
                     'mtk_drm_top_clk_isr_put'):
            match = re.search(r'^(?:static )?(?:void|int|bool) ' + name +
                              r'\([^;]*?\n\{.*?^\}', source, re.M | re.S)
            assert match, name
            print(match[0], file=dest)
    # Both panel drivers must filter the unused sibling before any shared
    # resource access. Run their real selection helper against a mock graph.
    for variant in ('36-02-0a', '42-02-0b'):
        panel = (drm.parent / 'panel' / f'panel-k10a-{variant}-dsc-vdo.c').read_text()
        probe = panel.split('static int lcm_probe(', 1)[1].split('\n}', 1)[0]
        assert probe.index('!chopin_panel_connected(dsi)') < probe.index('lcm_panel_supplies(p)')
        handoff = probe.split('if (lk_on) {', 1)[1].split('ctx->prepared = lk_on', 1)[0]
        assert 'lcm_panel_dvdd_enable(p)' in handoff and 'p->dvdd_on =' not in handoff
    (Path(tmp) / 'linux').mkdir()
    (Path(tmp) / 'linux/of_graph.h').touch()
    for name in ('display_idle_policy', 'clock_last_put_drains_isr', 'panel_handoff'):
        exe = Path(tmp) / name
        run(['cc', '-std=c11', '-Wall', '-Werror', '-I', tmp, f'scripts/{name}.c', '-o', exe], check=True)
        run([exe], check=True)
        print('PASS', name, flush=True)
    exe = Path(tmp) / 'spi'
    run(['rustc', '--edition=2021', '--test', 'scripts/spi_transfer_descriptor_oracle.rs', '-o', exe], check=True)
    run([exe], check=True)
    # Compile the actual Linux shell logic with mock IRQ, SPI and input APIs.
    touch = Path('drivers/rust/input/chopin_touch')
    shell = (touch / 'lib.rs').read_text()
    frame = (touch / 'frame.rs').read_text()
    methods = shell[shell.index('impl Panel {'):shell.index('    unsafe fn restore(')]
    drain = shell[shell.index('unsafe fn drain_irq('):shell.index('unsafe extern "C" fn resume_worker')]
    display = shell[shell.index('unsafe extern "C" fn bus_display('):shell.index('unsafe extern "C" fn stale_worker')]
    (Path(tmp) / 'transition.rs').write_text(methods + '}\n' + drain + display)
    (Path(tmp) / 'report.rs').write_text(frame[frame.index('pub(super) unsafe fn report('):
                                              frame.index('        if let (Report::Palm')] + '}}')
    lib = Path(tmp) / 'libchopin_hw.rlib'
    run(['rustc', '--edition=2021', '--crate-type=rlib', '--crate-name=chopin_hw',
         'drivers/rust/hw/src/lib.rs', '-o', lib], check=True)
    exe = Path(tmp) / 'touch'
    run(['rustc', '--edition=2021', '--test', 'scripts/touch_irq_trace.rs',
         '--extern', f'chopin_hw={lib}', '-o', exe], env=dict(os.environ, TRACE_DIR=tmp), check=True)
    run([exe], check=True)
    # Run the idle worker's actual QoS request scope with a deferred notifier.
    idle = Path('drivers/rust/platform/chopin_cpufreq/idle.rs').read_text()
    sample = idle.split('fn sample(', 1)[1].split('fn stop(', 1)[0]
    # A completed snapshot of the resume flag may precede the policy checks.
    # Never take a policy semaphore or trigger a notifier under the DVFS lock.
    for cpus in ('7, 7', '4, 6'):
        before = sample[:sample.index(f'check(s, {cpus}, &mut busy)')]
        before = re.sub(r'^[ \t]*let \w+ = LOCK\.with\(\|\| [^;{}\n]+\);$', '', before, flags=re.M)
        assert 'LOCK.with(' not in before
    assert 'LOCK.with(' not in idle.split('unsafe fn check(', 1)[1].split('fn sample(', 1)[0]
    start = idle.index('            if b::freq_qos_add_request(')
    end = idle.index('\n        }', start)
    qos = idle[start:end]
    (Path(tmp) / 'qos.rs').write_text('{' + qos + '}')
    exe = Path(tmp) / 'qos'
    run(['rustc', '--edition=2021', '--test', 'scripts/cpufreq_notifier.rs',
         '-o', exe], env=dict(os.environ, TRACE_DIR=tmp), check=True)
    run([exe], check=True)
    # Use the actual sample history and governor settings from the JM driver.
    mali = Path('drivers/vendor/mali/midgard/backend/gpu/mali_kbase_devfreq.c').read_text()
    start = mali.index('static const struct devfreq_simple_ondemand_data chopin_ondemand')
    end = mali.index('static int\nkbase_devfreq_status(', start)
    (Path(tmp) / 'mali_ondemand.h').write_text(mali[start:end])
    exe = Path(tmp) / 'mali_ondemand'
    run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', tmp,
         'scripts/mali_ondemand.c', '-o', exe], check=True)
    run([exe], check=True)
    print('PASS Mali governor history and LITTLE request thresholds')
