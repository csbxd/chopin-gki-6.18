// SPDX-License-Identifier: GPL-2.0-only
//! Xiaomi PowerHAL procfs control files. The CPUFreq core owns policy updates.
use crate::{
    cpufreq::Cluster,
    hw_traits::{integer, HwError, HwResult},
    kmi::proc::{File, Seq, Tree},
    status, with_domains, with_live,
};
use core::ffi::CStr;

const DDR: u8 = 8;
const CCI: u8 = 9;
fn cluster(tag: u8) -> HwResult<Cluster> {
    match tag & 3 {
        0 => Ok(Cluster::Little),
        1 => Ok(Cluster::Big),
        2 => Ok(Cluster::Prime),
        _ => Err(HwError::Invalid),
    }
}
fn show(tag: u8, m: &mut Seq) -> i32 {
    status(match tag {
        DDR => with_domains(|_, ddr| {
            let (opp, current) = ddr.status()?;
            m.field(c"opp=", opp);
            m.hex_line(c" hw_level=", current);
            Ok(())
        }),
        CCI => with_live(|ctl| {
            m.integer(i32::from(ctl.cci_perf()));
            Ok(())
        }),
        _ => with_live(|ctl| {
            let max = tag & 4 != 0;
            let c = cluster(tag)?;
            m.field(c"cluster ", c as i32);
            m.field(
                if max {
                    c" max_freq_limit = "
                } else {
                    c" min_freq_limit = "
                },
                ctl.ppm(c, max),
            );
            m.newline();
            Ok(())
        }),
    })
}
fn write(tag: u8, input: &[u8]) -> i32 {
    status(integer(input).and_then(|value| match tag {
        DDR => crate::request_ddr(value),
        CCI if matches!(value, 0 | 1) => {
            crate::with_transition(None, |ctl, _| ctl.set_cci_perf(value == 1))
        }
        CCI => Err(HwError::Invalid),
        _ => {
            let c = cluster(tag)?;
            with_live(|ctl| ctl.set_ppm(c, tag & 4 != 0, value))?;
            crate::opp::refresh(c);
            Ok(())
        }
    }))
}
const fn file(tag: u8) -> File {
    File { tag, show, write }
}
static LIMITS: [(&CStr, File); 6] = [
    (c"cluster_0_min_freq", file(0)),
    (c"cluster_0_max_freq", file(4)),
    (c"cluster_1_min_freq", file(1)),
    (c"cluster_1_max_freq", file(5)),
    (c"cluster_2_min_freq", file(2)),
    (c"cluster_2_max_freq", file(6)),
];
static MODE: File = file(CCI);
static BOOST: File = file(DDR);

pub(super) fn register() -> Result<[Tree; 3], i32> {
    let ppm = Tree::new(c"ppm")?;
    let policy = ppm.root().mkdir(c"policy")?;
    for (name, desc) in &LIMITS {
        policy.create(name, 0o664, desc)?;
    }
    let cpu = Tree::new(c"cpufreq")?;
    cpu.root().create(c"cpufreq_cci_mode", 0o644, &MODE)?;
    // Optional lab diagnostics must never prevent registration.
    if let Err(e) = crate::efficiency::register(&cpu) {
        kernel::pr_warn!("CPU profile controls unavailable rc={}\n", e);
    }
    let perf = Tree::new(c"perfmgr")?;
    perf.root()
        .mkdir(c"boost_ctrl")?
        .mkdir(c"dram_ctrl")?
        .create(c"ddr", 0o664, &BOOST)?;
    Ok([ppm, cpu, perf])
}
