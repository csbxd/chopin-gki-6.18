// SPDX-License-Identifier: GPL-2.0-only
//! Goodix side-fingerprint hardware control, matching the stock 4.14 ABI.
#![deny(unsafe_op_in_unsafe_fn)]

#[path = "../../core/chopin_bus/api.rs"]
mod chopin_bus;
#[path = "../../hw/src/goodix.rs"]
pub mod goodix;
#[path = "../../hw/src/hw_traits.rs"]
pub mod hw_traits;
#[path = "../../kmi/mod.rs"]
mod kmi;

use core::{
    ffi::c_void,
    mem, ptr,
    sync::atomic::{AtomicPtr, AtomicU32, Ordering},
};
use kernel::{bindings as b, prelude::*};
use kmi::{
    clk, gpio,
    i2c::{self, i2c_client, i2c_driver},
    input, irq, misc, platform,
    sync::{Mutex, Storage},
};

struct ChopinGoodix;
module! {
    type: ChopinGoodix,
    name: "chopin_goodix",
    authors: ["Chopin"],
    description: "Goodix side fingerprint controls",
    license: "GPL",
    alias: ["of:N*T*Cxiaomi,chopin-goodix-controls", "of:N*T*Cxiaomi,chopin-goodix-controlsC*"],
}

use goodix::*;
use hw_traits::{Delay, HwError, HwResult, I2cBus};
const NLMSG_HDR: usize = mem::size_of::<b::nlmsghdr>();
const NLMSG_SPACE: usize = (NLMSG_HDR + NLMSG_PAYLOAD + 3) & !3;

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn __alloc_skb(size: u32, priority: b::gfp_t, flags: i32, node: i32) -> *mut b::sk_buff;
    fn __nlmsg_put(
        skb: *mut b::sk_buff,
        portid: u32,
        seq: u32,
        type_: i32,
        len: i32,
        flags: i32,
    ) -> *mut b::nlmsghdr;
    fn netlink_unicast(sk: *mut b::sock, skb: *mut b::sk_buff, portid: u32, nonblock: i32) -> i32;
    fn netlink_kernel_release(sk: *mut b::sock);
    fn __netlink_kernel_create(
        net: *mut b::net,
        unit: i32,
        module: *mut b::module,
        cfg: *mut b::netlink_kernel_cfg,
    ) -> *mut b::sock;
    fn kfree_skb_partial(skb: *mut b::sk_buff, head_stolen: bool);
}

struct State {
    client: *mut i2c_client,
    reset: *mut b::gpio_desc,
    clock: *mut b::clk,
    irq: u32,
    gates: Gates,
    input: *mut input::input_dev,
    keys: Keys,
    opens: usize,
    notifier_registered: bool,
}

static GENERATION: Storage<usize> = Storage::zeroed();
static NOTIFIER: Storage<b::notifier_block> = Storage::zeroed();
static LOCK: Mutex = Mutex::new();
static STATE: Storage<*mut State> = Storage::zeroed();
static DRIVER: Storage<i2c_driver> = Storage::zeroed();
static NODE: misc::Misc = misc::Misc::new();
static MATCHES: platform::Matches<2> =
    platform::Matches::new([c"xiaomi,chopin-goodix-controls", c""]);
static NL_SOCK: AtomicPtr<b::sock> = AtomicPtr::new(ptr::null_mut());
static NL_PID: AtomicU32 = AtomicU32::new(0);

struct Rail(*mut i2c_client);
impl I2cBus for Rail {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        unsafe {
            if (*self.0).addr != addr {
                return Err(HwError::NoDev);
            }
            let Some((&reg, data)) = tx.split_first() else {
                return Err(HwError::Invalid);
            };
            let rc = if rx.is_empty() {
                i2c::i2c_smbus_write_i2c_block_data(self.0, reg, data.len() as u8, data.as_ptr())
            } else {
                i2c::i2c_smbus_read_i2c_block_data(self.0, reg, rx.len() as u8, rx.as_mut_ptr())
            };
            if rc < 0 {
                Err(HwError::Errno(rc))
            } else if rc != rx.len() as i32 {
                Err(HwError::Io)
            } else {
                Ok(())
            }
        }
    }
}
struct Sleep;
impl Delay for Sleep {
    fn delay_us(&mut self, us: u32) {
        unsafe { b::usleep_range_state(us as usize, us as usize + 1000, b::TASK_UNINTERRUPTIBLE) }
    }
}
fn power(s: &State, on: bool) -> i32 {
    if on {
        if let Err(err) = prepare(&mut Rail(s.client), &mut Sleep) {
            return err.to_errno();
        }
    }
    pulse(
        on,
        |v| unsafe { gpio::gpiod_set_value_cansleep(s.reset, i32::from(v)) },
        &mut Sleep,
    );
    0
}
// LOCK protects the session until remove disconnects STATE. The input core
// unregisters managed devices during devres teardown after remove returns.
fn reporter(dev: *mut input::input_dev) -> impl FnMut(u32, bool) {
    move |code, down| unsafe {
        input::input_report_key(dev, code, i32::from(down));
        input::input_sync(dev);
    }
}

impl State {
    fn irq(&mut self, on: bool) {
        self.gates.irq(on, |enable| unsafe {
            if enable {
                irq::enable_irq(self.irq)
            } else {
                irq::disable_irq(self.irq)
            }
        });
    }
    fn clock(&mut self, on: bool) -> i32 {
        self.gates.clock(on, |enable| unsafe {
            if enable {
                clk::clk_prepare_enable(self.clock)
            } else {
                clk::clk_disable_unprepare(self.clock);
                0
            }
        })
    }
    fn wake(&mut self, on: bool) -> i32 {
        self.gates.suspend(on, |enable| unsafe {
            if enable {
                irq::enable_irq_wake(self.irq)
            } else {
                irq::disable_irq_wake(self.irq)
            }
        })
    }
    fn exit(&mut self) {
        self.keys.release(reporter(self.input));
        self.irq(false);
        let clock = self.clock;
        // All logical users share one physical prepare. No new ioctl can
        // race this teardown while LOCK is held.
        self.gates
            .release_clock(|| unsafe { clk::clk_disable_unprepare(clock) });
        if self.notifier_registered {
            unsafe { chopin_bus::mi_disp_unregister_client(NOTIFIER.ptr()) };
            self.notifier_registered = false;
        }
    }
}
unsafe fn send_netlink_atomic(command: u8) {
    unsafe {
        let sock = NL_SOCK.load(Ordering::Acquire);
        let pid = NL_PID.load(Ordering::Acquire);
        if sock.is_null() || pid == 0 {
            return;
        }
        let skb = __alloc_skb(NLMSG_SPACE as u32, b::GFP_ATOMIC, 0, b::NUMA_NO_NODE);
        if skb.is_null() {
            return;
        }
        let nlh = __nlmsg_put(skb, 0, 0, 0, NLMSG_PAYLOAD as i32, 0);
        if nlh.is_null() {
            kfree_skb_partial(skb, false);
            return;
        }
        let payload = nlh.cast::<u8>().add(NLMSG_HDR);
        ptr::write_bytes(payload, 0, NLMSG_PAYLOAD);
        *payload = command;
        let _ = netlink_unicast(sock, skb, pid, b::MSG_DONTWAIT as i32);
    }
}

unsafe extern "C" fn netlink_recv(skb: *mut b::sk_buff) {
    unsafe {
        if skb.is_null() || (*skb).data.is_null() || (*skb).len < NLMSG_HDR as u32 {
            return;
        }
        // Use Linux's authenticated port, never the header's user-supplied pid.
        let cb = (&raw const (*skb).cb).cast::<b::netlink_skb_parms>();
        let len = (*(*skb).data.cast::<b::nlmsghdr>()).nlmsg_len;
        if len >= NLMSG_HDR as u32
            && len <= (*skb).len
            && (*cb).portid != 0
            && (*cb).creds.uid.val == 1000
        {
            NL_PID.store((*cb).portid, Ordering::Release);
        }
    }
}

unsafe extern "C" fn display_notify(
    _nb: *mut b::notifier_block,
    event: usize,
    data: *mut c_void,
) -> i32 {
    unsafe {
        if event != MI_DISP_DPMS_EVENT || data.is_null() {
            return 0;
        }
        // mi_disp_notifier.h passes a display ID followed by an aligned data pointer.
        let blank_ptr = data.cast::<*const i32>().add(1).read();
        if blank_ptr.is_null() {
            return 0;
        }
        let blank = *blank_ptr;
        match blank {
            MI_DISP_DPMS_ON => send_netlink_atomic(GF_NETLINK_SCREEN_ON),
            MI_DISP_DPMS_POWERDOWN => send_netlink_atomic(GF_NETLINK_SCREEN_OFF),
            _ => {}
        }
        0
    }
}

// File generations keep descriptors from a previous binding inert.
unsafe extern "C" fn open(_: *mut b::inode, file: *mut b::file) -> i32 {
    unsafe {
        LOCK.with(|| {
            let Some(s) = STATE.ptr().read().as_mut() else {
                return -(b::ENODEV as i32);
            };
            (*file).private_data = GENERATION.ptr().read() as *mut c_void;
            s.opens = s.opens.saturating_add(1);
            0
        })
    }
}
unsafe extern "C" fn release(_: *mut b::inode, file: *mut b::file) -> i32 {
    unsafe {
        LOCK.with(|| {
            if (*file).private_data as usize == GENERATION.ptr().read() {
                if let Some(s) = STATE.ptr().read().as_mut() {
                    s.opens = s.opens.saturating_sub(1);
                    if s.opens == 0 {
                        s.exit();
                        NL_PID.store(0, Ordering::Release);
                    }
                }
            }
        })
    };
    0
}
unsafe extern "C" fn ioctl(file: *mut b::file, op: u32, arg: usize) -> isize {
    unsafe {
        LOCK.with(|| {
            let Some(state) = STATE.ptr().read().as_mut() else {
                return -(b::ENODEV as isize);
            };
            if (*file).private_data as usize != GENERATION.ptr().read() {
                return -(b::ENODEV as isize);
            }
            match op {
                IO_INIT | IO_INIT_READ => {
                    if arg == 0 {
                        return -(b::EFAULT as isize);
                    }
                    let route = ROUTE;
                    if b::copy_to_user(arg as *mut c_void, (&route as *const u8).cast(), 1) != 0 {
                        return -(b::EFAULT as isize);
                    }
                    if !state.notifier_registered {
                        let rc = chopin_bus::mi_disp_register_client(NOTIFIER.ptr());
                        if rc != 0 {
                            return rc as isize;
                        }
                        state.notifier_registered = true;
                    }

                    0
                }
                IO_EXIT => {
                    state.exit();
                    0
                }
                IO_RESET => power(state, false) as isize,
                IO_IRQ_ON | IO_IRQ_OFF | IO_SLEEP => {
                    state.irq(op == IO_IRQ_ON);
                    0
                }
                IO_CLK_ON | IO_CLK_OFF => state.clock(op == IO_CLK_ON) as isize,
                IO_POWER_ON => power(state, true) as isize,
                IO_POWER_OFF => 0,
                IO_FW => {
                    if arg == 0 {
                        return -(b::EFAULT as isize);
                    }
                    let value = 0u8;
                    if b::copy_to_user(arg as *mut c_void, (&value as *const u8).cast(), 1) != 0 {
                        -(b::EFAULT as isize)
                    } else {
                        0
                    }
                }
                IO_KEY | IO_NAV => {
                    let mut record = [0u32; 2];
                    let len = if op == IO_KEY { 8 } else { 4 };
                    if b::copy_from_user(record.as_mut_ptr().cast(), arg as *const c_void, len) != 0
                    {
                        return -(b::EFAULT as isize);
                    }
                    state
                        .keys
                        .report(op, record, reporter(state.input))
                        .map_or_else(|e| e.to_errno() as isize, |()| 0)
                }
                IO_CHIP => {
                    if arg == 0 {
                        return -(b::EFAULT as isize);
                    }
                    let mut chip = [0u8; 8];
                    if b::copy_from_user(chip.as_mut_ptr().cast(), arg as *const c_void, chip.len())
                        != 0
                    {
                        -(b::EFAULT as isize)
                    } else {
                        0
                    }
                }
                _ => -(b::ENOTTY as isize),
            }
        })
    }
}

unsafe extern "C" fn irq_handler(_: i32, data: *mut c_void) -> b::irqreturn {
    unsafe {
        // Keep the system awake while the HAL consumes the fingerprint event.
        b::pm_wakeup_dev_event(data.cast(), 2000, false);
        send_netlink_atomic(GF_NETLINK_IRQ);
        b::irqreturn::IRQ_HANDLED
    }
}

unsafe extern "C" fn probe(client: *mut i2c_client) -> i32 {
    unsafe {
        let dev = &raw mut (*client).dev;
        let reset = gpio::devm_gpiod_get(dev, c"reset".as_ptr(), gpio::GPIOD_OUT_HIGH);
        if b::IS_ERR(reset.cast()) {
            return b::PTR_ERR(reset.cast()) as i32;
        }
        let clock = clk::devm_clk_get(dev, c"spi1".as_ptr());
        if b::IS_ERR(clock.cast()) {
            return b::PTR_ERR(clock.cast()) as i32;
        }
        let irqno = (*client).irq;
        if irqno <= 0 {
            return -(b::EINVAL as i32);
        }
        let state =
            platform::devm_kzalloc(dev, mem::size_of::<State>(), b::GFP_KERNEL).cast::<State>();
        if state.is_null() {
            return -(b::ENOMEM as i32);
        }
        let input = input::devm_input_allocate_device(dev);
        if input.is_null() {
            return -(b::ENOMEM as i32);
        }
        (*input).name = c"uinput-goodix".as_ptr();
        (*input).id.bustype = 0x06; // BUS_VIRTUAL
        for code in capabilities() {
            input::input_set_capability(input, input::EV_KEY, code);
        }
        state.write(State {
            input,
            keys: Keys::default(),
            client,
            reset,
            clock,
            irq: irqno as u32,
            gates: Gates::default(),
            opens: 0,
            notifier_registered: false,
        });
        (*NOTIFIER.ptr()).notifier_call = Some(display_notify);
        let rc = power(&*state, true);
        if rc != 0 {
            return rc;
        }
        let rc = input::input_register_device(input);
        if rc != 0 {
            return rc;
        }
        let rc = irq::devm_request_threaded_irq(
            dev,
            irqno as u32,
            None,
            Some(irq_handler),
            (b::IRQF_TRIGGER_RISING | b::IRQF_ONESHOT | b::IRQF_NO_AUTOEN) as usize,
            c"chopin-goodix".as_ptr(),
            dev.cast(),
        );
        if rc < 0 {
            return rc;
        }
        let mut cfg = b::netlink_kernel_cfg::default();
        cfg.input = Some(netlink_recv);
        let socket = __netlink_kernel_create(
            &raw mut b::init_net,
            i32::from(ROUTE),
            ptr::null_mut(),
            &mut cfg,
        );
        if socket.is_null() {
            return -(b::EADDRINUSE as i32);
        }

        b::device_set_wakeup_capable(dev, true);
        let rc = b::device_set_wakeup_enable(dev, true);
        if rc != 0 {
            b::device_set_wakeup_capable(dev, false);
            netlink_kernel_release(socket);
            return rc;
        }
        NL_SOCK.store(socket, Ordering::Release);
        i2c::i2c_set_clientdata(client, state.cast());
        LOCK.with(|| {
            GENERATION
                .ptr()
                .write(GENERATION.ptr().read().wrapping_add(1));
            STATE.ptr().write(state);
        });
        let rc = NODE.register(dev);
        if rc != 0 {
            b::device_set_wakeup_enable(dev, false);
            b::device_set_wakeup_capable(dev, false);
            NL_SOCK.store(ptr::null_mut(), Ordering::Release);
            LOCK.with(|| STATE.ptr().write(ptr::null_mut()));
            netlink_kernel_release(socket);
            return rc;
        }
        0
    }
}

unsafe extern "C" fn remove(client: *mut i2c_client) {
    unsafe {
        NODE.unregister();
        LOCK.with(|| {
            let state = STATE.ptr().replace(ptr::null_mut());
            (*state).wake(false);
            (*state).exit();
        });
        let dev = &raw mut (*client).dev;
        b::device_set_wakeup_enable(dev, false);
        b::device_set_wakeup_capable(dev, false);
        // disable_irq and unregister drain both producers before socket release.
        netlink_kernel_release(NL_SOCK.swap(ptr::null_mut(), Ordering::AcqRel));
        NL_PID.store(0, Ordering::Release);
    }
}
unsafe extern "C" fn suspend(_: *mut b::device) -> i32 {
    unsafe { LOCK.with(|| STATE.ptr().read().as_mut().map_or(0, |s| s.wake(true))) }
}
unsafe extern "C" fn resume(_: *mut b::device) -> i32 {
    unsafe { LOCK.with(|| STATE.ptr().read().as_mut().map_or(0, |s| s.wake(false))) }
}
static PM: b::dev_pm_ops = b::dev_pm_ops {
    suspend: Some(suspend),
    resume: Some(resume),
    ..unsafe { mem::zeroed() }
};
impl kernel::Module for ChopinGoodix {
    fn init(owner: &'static ThisModule) -> Result<Self> {
        unsafe {
            LOCK.init(c"chopin_goodix");
            NODE.init_ops(
                owner.as_ptr(),
                c"goodix_fp",
                misc::Operations {
                    open: Some(open),
                    release: Some(release),
                    ioctl: Some(ioctl),
                    compat_ioctl: Some(b::compat_ptr_ioctl),
                    ..misc::Operations::default()
                },
            );
            let driver = DRIVER.ptr();
            (*driver).probe = Some(probe);
            (*driver).remove = Some(remove);
            (*driver).driver.name = c"chopin-goodix".as_ptr();
            (*driver).driver.of_match_table = MATCHES.as_ptr();
            (*driver).driver.pm = &PM;
            (*driver).driver.owner = owner.as_ptr();
            let rc = i2c::i2c_register_driver(owner.as_ptr(), driver);
            if rc < 0 {
                return Err(kernel::error::Error::from_errno(rc));
            }
        }
        Ok(Self)
    }
}
impl Drop for ChopinGoodix {
    fn drop(&mut self) {
        unsafe { i2c::i2c_del_driver(DRIVER.ptr()) }
    }
}
