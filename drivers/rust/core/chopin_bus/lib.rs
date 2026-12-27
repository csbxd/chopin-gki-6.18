// SPDX-License-Identifier: GPL-2.0-only
//! Sleepable cross-driver services. See linux/chopin_bus.h for caller contracts.
#![deny(unsafe_op_in_unsafe_fn)]

mod api;
#[path = "../../hw/src/bus.rs"]
pub mod bus;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;

use api::{Camera, Cpu, Mdp, Thermal, Touch};
use core::{
    ffi::{c_void, CStr},
    ptr::{self, NonNull},
};
use kernel::{bindings as b, prelude::*};
use kmi::{
    notifier::Blocking,
    sync::{Mutex, Storage},
};

module! {
    type: ChopinBus,
    name: "chopin_bus",
    authors: ["Chopin"],
    description: "Chopin display, touch, cooling and media services",
    license: "GPL",
}

struct ChopinBus;

struct Service<T> {
    sem: Storage<b::rw_semaphore>,
    key: Storage<b::lock_class_key>,
    slot: Storage<bus::Slot<NonNull<T>>>,
}

impl<T: 'static> Service<T> {
    const fn new() -> Self {
        Self {
            sem: Storage::zeroed(),
            key: Storage::zeroed(),
            slot: Storage::zeroed(),
        }
    }

    unsafe fn init(&'static self, name: &'static CStr) {
        unsafe {
            self.slot.ptr().write(bus::Slot::EMPTY);
            b::__init_rwsem(self.sem.ptr(), name.as_ptr(), self.key.ptr());
        }
    }

    // Providers keep immutable tables live until the writer drains all readers.
    unsafe fn update(&'static self, ops: *const T, register: bool) -> i32 {
        let Some(ops) = NonNull::new(ops.cast_mut()) else {
            return -(b::EINVAL as i32);
        };
        unsafe {
            b::down_write(self.sem.ptr());
            let rc = (*self.slot.ptr()).update(ops, register);
            b::up_write(self.sem.ptr());
            rc.map_or_else(|err| err.to_errno(), |_| 0)
        }
    }

    fn read<R>(&'static self, f: impl FnOnce(&bus::Slot<NonNull<T>>) -> R) -> R {
        // SAFETY: module init precedes all consumers. A writer cannot replace
        // the table or return from unregister while this read lock is held.
        unsafe {
            b::down_read(self.sem.ptr());
            let result = f(&*self.slot.ptr());
            b::up_read(self.sem.ptr());
            result
        }
    }

    fn call<R>(&'static self, absent: R, f: impl FnOnce(&T) -> R) -> R {
        self.read(|slot| slot.dispatch(absent, |p| f(unsafe { p.as_ref() })))
    }
}

static DISPLAY: Blocking = Blocking::new();
static TOUCH_EVENTS: Mutex = Mutex::new();
static LATEST: Storage<bus::PanelState> = Storage::zeroed();
static TOUCH: Service<Touch> = Service::new();
static THERMAL: Service<Thermal> = Service::new();
static CPU: Service<Cpu> = Service::new();
static CAMERA: Service<Camera> = Service::new();
static MDP: Service<Mdp> = Service::new();
static CODEC: Mutex = Mutex::new();

impl kernel::Module for ChopinBus {
    fn init(_: &'static ThisModule) -> Result<Self> {
        // No dependent module can call these services before init returns.
        unsafe {
            DISPLAY.init(c"chopin_display");
            TOUCH_EVENTS.init(c"touch_events");
            LATEST.ptr().write(bus::PanelState::default());
            TOUCH.init(c"chopin_touch");
            THERMAL.init(c"chopin_thermal");
            CPU.init(c"chopin_cpu");
            CAMERA.init(c"chopin_camera");
            MDP.init(c"chopin_mdp");
            CODEC.init(c"chopin_codec_transition");
        }
        Ok(Self)
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn chopin_bus_disp_register_notifier(nb: *mut b::notifier_block) -> i32 {
    unsafe { DISPLAY.register(nb) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn chopin_bus_disp_unregister_notifier(nb: *mut b::notifier_block) -> i32 {
    unsafe { DISPLAY.unregister(nb) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn chopin_bus_disp_notify(event: usize, data: *mut c_void) -> i32 {
    unsafe { DISPLAY.notify(event, data) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn mi_disp_register_client(nb: *mut b::notifier_block) -> i32 {
    unsafe { DISPLAY.register(nb) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn mi_disp_unregister_client(nb: *mut b::notifier_block) -> i32 {
    unsafe { DISPLAY.unregister(nb) }
}

macro_rules! service {
    ($slot:ident, $ty:ty, $register:ident, $unregister:ident) => {
        #[unsafe(no_mangle)]
        unsafe extern "C" fn $register(ops: *const $ty) -> i32 {
            unsafe { $slot.update(ops, true) }
        }
        #[unsafe(no_mangle)]
        unsafe extern "C" fn $unregister(ops: *const $ty) -> i32 {
            unsafe { $slot.update(ops, false) }
        }
    };
}
// Publication and replay share the same serialization as DRM notifications.
// An OFF replay cannot safely issue a command to a panel already powered down.
#[unsafe(no_mangle)]
unsafe extern "C" fn chopin_bus_touch_register_ops(ops: *const Touch) -> i32 {
    unsafe {
        TOUCH_EVENTS.with(|| {
            let rc = TOUCH.update(ops, true);
            if rc == 0 {
                let state = &*LATEST.ptr();
                if let (Some(on), Some(f)) = (state.on, (*ops).display_notify) {
                    f(on, state.generation, true);
                }
            }
            rc
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn chopin_bus_touch_unregister_ops(ops: *const Touch) -> i32 {
    unsafe { TOUCH_EVENTS.with(|| TOUCH.update(ops, false)) }
}

service!(
    THERMAL,
    Thermal,
    chopin_bus_thermal_register_ops,
    chopin_bus_thermal_unregister_ops
);
service!(
    CPU,
    Cpu,
    chopin_bus_cpu_register_ops,
    chopin_bus_cpu_unregister_ops
);
service!(
    CAMERA,
    Camera,
    chopin_bus_cam_register_ops,
    chopin_bus_cam_unregister_ops
);
service!(
    MDP,
    Mdp,
    chopin_bus_mdp_register_ops,
    chopin_bus_mdp_unregister_ops
);

#[unsafe(no_mangle)]
extern "C" fn chopin_bus_touch_gesture_enabled() -> bool {
    unsafe { TOUCH.call(false, |ops| ops.gesture_enabled.is_some_and(|f| f())) }
}

#[unsafe(no_mangle)]
extern "C" fn chopin_bus_touch_doubleclick_enabled() -> bool {
    unsafe { TOUCH.call(false, |ops| ops.doubleclick_enabled.is_some_and(|f| f())) }
}

#[unsafe(no_mangle)]
extern "C" fn chopin_bus_touch_display_notify(on: bool) {
    unsafe {
        TOUCH_EVENTS.with(|| {
            let state = &mut *LATEST.ptr();
            state.record(on);
            TOUCH.call((), |ops| {
                if let Some(f) = ops.display_notify {
                    f(on, state.generation, false)
                }
            });
        })
    }
}

#[unsafe(no_mangle)]
extern "C" fn chopin_bus_touch_retention(retained: bool) {
    unsafe {
        TOUCH_EVENTS.with(|| {
            TOUCH.call((), |ops| {
                if let Some(f) = ops.retention {
                    f(retained)
                }
            });
        })
    }
}

#[unsafe(no_mangle)]
extern "C" fn chopin_bus_thermal_scene() -> i32 {
    unsafe { THERMAL.call(0, |ops| ops.scene.map_or(0, |f| f())) }
}

#[unsafe(no_mangle)]
extern "C" fn chopin_bus_thermal_display_notify(on: bool) {
    unsafe {
        THERMAL.call((), |ops| {
            if let Some(f) = ops.display_notify {
                f(on)
            }
        })
    }
}

#[unsafe(no_mangle)]
extern "C" fn chopin_bus_cpu_set_cluster_max(cluster: i32, max_khz: i32) -> i32 {
    let absent = -(b::ENODEV as i32);
    unsafe {
        CPU.call(absent, |ops| {
            ops.set_cluster_max.map_or(absent, |f| f(cluster, max_khz))
        })
    }
}

#[unsafe(no_mangle)]
extern "C" fn chopin_bus_cam_get() -> *const Camera {
    CAMERA.read(|slot| {
        slot.acquire(|p| unsafe { b::try_module_get((p.as_ref().owner)()) })
            .map_or(ptr::null(), |p| p.as_ptr().cast_const())
    })
}
#[unsafe(no_mangle)]
unsafe extern "C" fn chopin_bus_cam_put(ops: *const Camera) {
    unsafe { b::module_put(((*ops).owner)()) }
}
#[unsafe(no_mangle)]
extern "C" fn chopin_bus_cam_prepare_codec() -> i32 {
    unsafe { CAMERA.call(-(b::ENODEV as i32), |ops| (ops.prepare_codec)()) }
}

#[unsafe(no_mangle)]
extern "C" fn chopin_bus_mdp_get() -> *const Mdp {
    // The camera holds the operations across asynchronous CMDQ submissions.
    MDP.read(|slot| {
        slot.acquire(|ops| unsafe { b::try_module_get(ops.as_ref().owner) })
            .map_or(ptr::null(), |ops| ops.as_ptr().cast_const())
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn chopin_bus_mdp_put(ops: *const Mdp) {
    unsafe { b::module_put((*ops).owner) }
}

#[unsafe(no_mangle)]
extern "C" fn chopin_bus_codec_transition_mutex() -> *mut b::mutex {
    CODEC.raw()
}

#[unsafe(no_mangle)]
extern "C" fn chopin_bus_codec_transition_lock() {
    unsafe { b::mutex_lock(CODEC.raw()) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn chopin_bus_codec_transition_unlock() {
    unsafe { b::mutex_unlock(CODEC.raw()) }
}
