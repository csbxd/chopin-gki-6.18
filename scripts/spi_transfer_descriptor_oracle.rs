// SPDX-License-Identifier: GPL-2.0-only
//! rustc --edition 2021 --test scripts/spi_transfer_descriptor_oracle.rs
//! Compile the production KMI builder against an in-process synchronous SPI core.
#![deny(unsafe_op_in_unsafe_fn)]
extern crate self as kernel;
use std::{
    ffi::c_void,
    mem::offset_of,
    ptr,
    sync::atomic::{AtomicBool, Ordering},
};

pub mod bindings {
    use super::*;
    pub const EINVAL: i32 = 22;
    pub const EMSGSIZE: i32 = 90;
    pub const EIO: i32 = 5;
    #[repr(C)]
    pub struct list_head {
        pub next: *mut Self,
        pub prev: *mut Self,
    }
    #[repr(C)]
    pub struct sg_table(pub [u64; 2]);
    #[repr(C)]
    pub struct device(pub [u64; 116]);
    #[repr(C)]
    pub struct device_driver(pub [u64; 22]);
    #[repr(C)]
    pub struct module(pub u64);
    #[repr(C)]
    pub struct gpio_desc(pub u64);
    #[repr(C)]
    pub struct spi_device_id(pub u64);
    pub fn driver_unregister(_: *mut device_driver) {}
    pub fn dev_set_drvdata(_: *mut device, _: *mut c_void) {}
    pub fn dev_get_drvdata(_: *const device) -> *mut c_void {
        ptr::null_mut()
    }
}
mod ffi {
    pub struct Borrowed<'a, T>(pub &'a mut T);
    impl<T> Borrowed<'_, T> {
        pub fn ptr(&self) -> *mut T {
            std::ptr::from_ref(self.0).cast_mut()
        }
    }
}
macro_rules! layout {
    ($ty:ty, $size:expr, $($field:ident:$off:expr,)+) => {
        const _:()={assert!(core::mem::size_of::<$ty>()==$size);$(assert!(core::mem::offset_of!($ty,$field)==$off);)+};
    };
}
macro_rules! opaque {
    ($ty:ident,$size:expr) => {
        #[repr(C)]
        pub struct $ty([u8; $size]);
    };
}
#[path = "../drivers/rust/kmi/spi.rs"]
mod spi;
static SHORT: AtomicBool = AtomicBool::new(false);
#[export_name = "spi_sync"]
extern "C" fn sync_mock(_: *mut spi::spi_device, msg: *mut spi::spi_message) -> i32 {
    // SAFETY: called synchronously from the builder with its pinned message.
    unsafe {
        let head = &raw mut (*msg).transfers;
        let mut node = (*head).next;
        while node != head {
            let x = node
                .byte_sub(offset_of!(spi::spi_transfer, transfer_list))
                .cast::<spi::spi_transfer>();
            (*msg).actual_length += (*x).len;
            node = (*node).next;
        }
        (*msg).actual_length -= u32::from(SHORT.load(Ordering::Relaxed));
    }
    0
}
#[test]
fn spi_transfer_descriptor_oracle() {
    let _ = (
        spi::spi_unregister_driver,
        spi::spi_set_drvdata,
        spi::spi_get_drvdata,
        spi::spi_setup,
        spi::spi_write_then_read,
        ffi::Borrowed::<spi::spi_device>::write_then_read,
    );
    // SAFETY: zero is a valid representation of these POD KMI objects.
    let mut dev: spi::spi_device = unsafe { std::mem::zeroed() };
    let dev = ffi::Borrowed(&mut dev);
    let mut slots: [spi::spi_transfer; 32] = unsafe { std::mem::zeroed() };
    let data = [0u32; 33];
    let bytes = unsafe { std::slice::from_raw_parts(data.as_ptr().cast::<u8>(), 132) };
    for count in [1, 2, 31, 32, 2, 1] {
        for slot in &mut slots {
            slot.rx_buf = ptr::dangling_mut();
            slot.tx_sg.0 = [1; 2];
            slot.rx_sg.0 = [2; 2];
            slot.flags = 65535;
            slot.rx_dma = 1;
            slot.tx_dma = 1;
            slot.tx_sg_mapped = true;
            slot.rx_sg_mapped = true;
        }
        for short in [false, true] {
            SHORT.store(short, Ordering::Relaxed);
            let chunks = (0..count)
                .map(|i| unsafe { spi::DmaTx::new(&bytes[..if i % 2 == 0 { 3 } else { 129 }]) });
            assert_eq!(
                dev.write_batch_tx_only(&mut slots, chunks),
                if short { -5 } else { 0 }
            );
            for (i, x) in slots[..count].iter().enumerate() {
                let next = i + 1 < count;
                assert_eq!(x.flags, if next { 4 } else { 0 });
                assert_eq!(
                    (x.cs_change_delay.value, x.cs_change_delay.unit),
                    (0, u8::from(next))
                );
                assert_eq!(x.len, if i % 2 == 0 { 3 } else { 129 });
                assert_eq!(x.tx_buf, bytes.as_ptr().cast());
                assert!(x.rx_buf.is_null() && !x.tx_sg_mapped && !x.rx_sg_mapped);
                assert_eq!(
                    (x.tx_sg.0, x.rx_sg.0, x.tx_dma, x.rx_dma),
                    ([0; 2], [0; 2], 0, 0)
                );
            }
        }
    }
}
