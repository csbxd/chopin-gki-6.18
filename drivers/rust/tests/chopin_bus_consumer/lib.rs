// SPDX-License-Identifier: GPL-2.0-only
//! Downstream link and callback smoke test. Load only on an idle test bus.
#![deny(unsafe_op_in_unsafe_fn)]
#[path = "../../core/chopin_bus/api.rs"]
mod api;

use api::*;
use kernel::prelude::*;

module! {
    type: BusConsumer,
    name: "chopin_bus_consumer",
    authors: ["Chopin"],
    description: "Chopin bus ABI smoke test",
    license: "GPL",
}

struct BusConsumer;

extern "C" fn check(cluster: i32, max_khz: i32) -> i32 {
    if (cluster, max_khz) == (2, -1) {
        42
    } else {
        0
    }
}

static OPS: Cpu = Cpu {
    set_cluster_max: Some(check),
};

impl kernel::Module for BusConsumer {
    fn init(_: &'static ThisModule) -> Result<Self> {
        unsafe {
            chopin_bus_codec_transition_lock();
            chopin_bus_codec_transition_unlock();
            kernel::error::to_result(chopin_bus_cpu_register_ops(&OPS))?;
            let rc = chopin_bus_cpu_set_cluster_max(2, -1);
            kernel::error::to_result(chopin_bus_cpu_unregister_ops(&OPS))?;
            if rc != 42 {
                return Err(EIO);
            }
        }
        Ok(Self)
    }
}
