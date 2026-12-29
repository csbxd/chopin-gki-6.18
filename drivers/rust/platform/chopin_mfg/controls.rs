// SPDX-License-Identifier: GPL-2.0-only
//! Root-only, expiring selector trials. Entire module absent in release.
use crate::{
    efficiency::{now_ms, temperatures},
    hw_traits::{integer, HwError},
    kmi::proc::{File, Seq, Tree},
    mfg::Trim,
    tuning, with_controller,
};
use kernel::{bindings as b, pr_err};

pub(super) type Files = Option<Tree>;
const LEASE_MS: u64 = 300_000;
const TRIM: u8 = 0;
const STATUS: u8 = 1;

fn show(tag: u8, seq: &mut Seq) -> i32 {
    with_controller(|m, policy| {
        // A delayed worker must not let reads report or extend an expired
        // reduction. Revoke it synchronously under the same lock as CCF.
        let now = now_ms();
        policy.enforce(m, now);
        let requested = policy.window.requested(now);
        if tag == TRIM {
            seq.integer(i32::from(requested.steps()));
            return Ok(());
        }
        let verify_rc = m.verify_live().map_or_else(|err| err.to_errno(), |()| 0);
        let (khz, uv) = m.live();
        let remaining = policy.window.remaining_ms(now).min(LEASE_MS);
        let [t0, t1] = policy.window.temperatures(now).unwrap_or([i32::MIN; 2]);
        seq.field(c"qualified=", i32::from(policy.qualified));
        seq.field(c" boot_ready=", i32::from(tuning::boot_ready()));
        seq.field(c" requested=", i32::from(requested.steps()));
        seq.field(c" remaining_ms=", remaining as i32);
        seq.field(c" applied=", i32::from(m.trim().steps()));
        seq.field(c" gpu0_mc=", t0);
        seq.field(c" gpu1_mc=", t1);
        seq.field(c" khz=", khz as i32);
        seq.field(c" ccf_khz=", m.ccf_khz() as i32);
        seq.field(c" nominal_uv=", m.nominal_uv() as i32);
        seq.field(c" uv=", uv as i32);
        seq.field(c" verify_rc=", verify_rc);
        seq.field(c" restoring=", i32::from(m.restoring()));
        seq.field(c" fault=", m.fault().map_or(0, |err| err.to_errno()));
        seq.newline();
        Ok(())
    })
}

fn write(tag: u8, input: &[u8]) -> i32 {
    if tag != TRIM {
        return -(b::EACCES as i32);
    }
    let requested = match integer(input).and_then(Trim::new) {
        Ok(steps) => steps,
        Err(err) => return err.to_errno(),
    };
    let generation = crate::generation();
    let at = now_ms();
    let temps = (requested != Trim::NOMINAL).then(temperatures).flatten();
    with_controller(|m, policy| {
        if requested != Trim::NOMINAL {
            if generation != Some(policy.generation()) {
                return Err(HwError::Again);
            }
            if !policy.qualified {
                return Err(HwError::NoDev);
            }
            if !tuning::boot_ready() {
                return Err(HwError::Again);
            }
            if let Some(err) = m.fault() {
                return Err(err);
            }
        }
        let now = now_ms();
        policy
            .window
            .replace(requested, now.saturating_add(LEASE_MS));
        // A newer worker may have sampled while this writer waited for LIVE.
        // Always revoke synchronously. A delayed or superseded reading must
        // not enable a reduction until another sample is available.
        let result = policy.replace(m, at, now, temps);
        if requested != Trim::NOMINAL && result.is_err() {
            // Discard this lease and all in-flight readings before exposing
            // an error to userspace. Keep the original error even if the
            // voltage rollback itself needs a worker retry.
            policy.window.replace(Trim::NOMINAL, 0);
            let _ = m.tune(Trim::NOMINAL);
        }
        result
    })
}

static REQUEST: File = File {
    tag: TRIM,
    show,
    write,
};
static REPORT: File = File {
    tag: STATUS,
    show,
    write,
};

fn create() -> Result<Tree, i32> {
    let tree = Tree::new(c"chopin_mfg")?;
    tree.root().create(c"trim", 0o600, &REQUEST)?;
    tree.root().create(c"status", 0o400, &REPORT)?;
    Ok(tree)
}

pub(super) fn register() -> Files {
    match create() {
        Ok(tree) => Some(tree),
        Err(rc) => {
            pr_err!("chopin-mfg: trial controls unavailable: {}\n", rc);
            None
        }
    }
}
