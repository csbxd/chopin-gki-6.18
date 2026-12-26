// SPDX-License-Identifier: GPL-2.0-only
#![deny(unsafe_op_in_unsafe_fn)]
use super::ffi::Borrowed;
use core::ffi::{c_char, c_void};
use kernel::bindings as b;

opaque!(ptp_system_timestamp, 40);
opaque!(spi_controller, 1600);
opaque!(spi_offload, 32);
opaque!(spi_statistics, 224);

#[repr(C)]
pub(crate) struct spi_driver {
    pub(crate) id_table: *const b::spi_device_id,
    pub(crate) probe: Option<unsafe extern "C" fn(*mut spi_device) -> i32>,
    pub(crate) remove: Option<unsafe extern "C" fn(*mut spi_device)>,
    pub(crate) shutdown: Option<unsafe extern "C" fn(*mut spi_device)>,
    pub(crate) driver: b::device_driver,
    pub(crate) __kabi_reserved1: u64,
}
layout!(spi_driver, 216, id_table: 0, probe: 8, remove: 16, shutdown: 24,
    driver: 32, __kabi_reserved1: 208,);

#[repr(C)]
pub(crate) struct spi_device {
    pub(crate) dev: b::device,
    pub(crate) controller: *mut spi_controller,
    pub(crate) max_speed_hz: u32,
    pub(crate) bits_per_word: u8,
    pub(crate) rt: bool,
    pub(crate) mode: u32,
    pub(crate) irq: i32,
    pub(crate) controller_state: *mut c_void,
    pub(crate) controller_data: *mut c_void,
    pub(crate) modalias: [c_char; 32],
    pub(crate) pcpu_statistics: *mut spi_statistics,
    pub(crate) word_delay: spi_delay,
    pub(crate) cs_setup: spi_delay,
    pub(crate) cs_hold: spi_delay,
    pub(crate) cs_inactive: spi_delay,
    pub(crate) chip_select: [u8; 4],
    pub(crate) num_chipselect: u8,
    /// Low four bits, one per chip select.
    pub(crate) cs_index_mask: u8,
    pub(crate) cs_gpiod: [*mut b::gpio_desc; 4],
    pub(crate) __kabi_reserved1: u64,
    pub(crate) __kabi_reserved2: u64,
}
layout!(spi_device, 1080, dev: 0, controller: 928, max_speed_hz: 936, bits_per_word: 940,
    rt: 941, mode: 944, irq: 948, controller_state: 952, controller_data: 960,
    modalias: 968, pcpu_statistics: 1000, word_delay: 1008, cs_setup: 1012,
    cs_hold: 1016, cs_inactive: 1020, chip_select: 1024, num_chipselect: 1028,
    cs_index_mask: 1029, cs_gpiod: 1032, __kabi_reserved1: 1064, __kabi_reserved2: 1072,);

#[repr(C)]
pub(crate) struct spi_message {
    pub(crate) transfers: b::list_head,
    pub(crate) spi: *mut spi_device,
    pub(crate) pre_optimized: bool,
    pub(crate) optimized: bool,
    pub(crate) prepared: bool,
    pub(crate) status: i32,
    pub(crate) complete: Option<unsafe extern "C" fn(*mut c_void)>,
    pub(crate) context: *mut c_void,
    pub(crate) frame_length: u32,
    pub(crate) actual_length: u32,
    pub(crate) queue: b::list_head,
    pub(crate) state: *mut c_void,
    pub(crate) opt_state: *mut c_void,
    pub(crate) offload: *mut spi_offload,
    pub(crate) resources: b::list_head,
    pub(crate) __kabi_reserved1: u64,
}
layout!(spi_message, 120, transfers: 0, spi: 16, pre_optimized: 24, optimized: 25,
    prepared: 26, status: 28, complete: 32, context: 40, frame_length: 48,
    actual_length: 52, queue: 56, state: 72, opt_state: 80, offload: 88,
    resources: 96, __kabi_reserved1: 112,);

#[repr(C)]
pub(crate) struct spi_transfer {
    pub(crate) tx_buf: *const c_void,
    pub(crate) rx_buf: *mut c_void,
    pub(crate) len: u32,
    pub(crate) error: u16,
    pub(crate) tx_sg_mapped: bool,
    pub(crate) rx_sg_mapped: bool,
    pub(crate) tx_sg: b::sg_table,
    pub(crate) rx_sg: b::sg_table,
    pub(crate) tx_dma: u64,
    pub(crate) rx_dma: u64,
    /// Little-endian bitfields: dummy_data:1, cs_off:1, cs_change:1,
    /// tx_nbits:4, rx_nbits:4, timestamped:1. Leave bits 12..15 clear.
    pub(crate) flags: u16,
    pub(crate) dtr_mode: bool,
    pub(crate) bits_per_word: u8,
    pub(crate) delay: spi_delay,
    pub(crate) cs_change_delay: spi_delay,
    pub(crate) word_delay: spi_delay,
    pub(crate) speed_hz: u32,
    pub(crate) effective_speed_hz: u32,
    pub(crate) offload_flags: u32,
    pub(crate) ptp_sts_word_pre: u32,
    pub(crate) ptp_sts_word_post: u32,
    pub(crate) ptp_sts: *mut ptp_system_timestamp,
    pub(crate) transfer_list: b::list_head,
    pub(crate) __kabi_reserved1: u64,
}
layout!(spi_transfer, 144, tx_buf: 0, rx_buf: 8, len: 16, error: 20, tx_sg_mapped: 22,
    rx_sg_mapped: 23, tx_sg: 24, rx_sg: 40, tx_dma: 56, rx_dma: 64, flags: 72,
    dtr_mode: 74, bits_per_word: 75, delay: 76, cs_change_delay: 80, word_delay: 84,
    speed_hz: 88, effective_speed_hz: 92, offload_flags: 96, ptp_sts_word_pre: 100,
    ptp_sts_word_post: 104, ptp_sts: 112, transfer_list: 120, __kabi_reserved1: 136,);

#[repr(C)]
pub(crate) struct spi_delay {
    pub(crate) value: u16,
    pub(crate) unit: u8,
}
layout!(spi_delay, 4, value: 0, unit: 2,);

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn __spi_register_driver(owner: *mut b::module, sdrv: *mut spi_driver) -> i32;
    pub(crate) fn spi_sync(spi: *mut spi_device, message: *mut spi_message) -> i32;
    pub(crate) fn spi_setup(spi: *mut spi_device) -> i32;
    pub(crate) fn spi_write_then_read(
        spi: *mut spi_device,
        txbuf: *const c_void,
        n_tx: u32,
        rxbuf: *mut c_void,
        n_rx: u32,
    ) -> i32;
}

pub(crate) use b::driver_unregister;

pub(crate) unsafe fn spi_unregister_driver(driver: *mut spi_driver) {
    unsafe { driver_unregister(&raw mut (*driver).driver) }
}

pub(crate) unsafe fn spi_set_drvdata(spi: *mut spi_device, data: *mut c_void) {
    unsafe { b::dev_set_drvdata(&raw mut (*spi).dev, data) }
}

pub(crate) unsafe fn spi_get_drvdata(spi: *const spi_device) -> *mut c_void {
    unsafe { b::dev_get_drvdata(&raw const (*spi).dev) }
}

/// Initialize at the final address; list heads are self-referential.
pub(crate) unsafe fn spi_message_init(msg: *mut spi_message) {
    unsafe {
        msg.write_bytes(0, 1);
        for head in [&raw mut (*msg).transfers, &raw mut (*msg).resources] {
            (*head).next = head;
            (*head).prev = head;
        }
    }
}

/// Both objects must stay pinned through completion. Transfer must be unlinked.
pub(crate) unsafe fn spi_message_add_tail(xfer: *mut spi_transfer, msg: *mut spi_message) {
    unsafe {
        let head = &raw mut (*msg).transfers;
        let node = &raw mut (*xfer).transfer_list;
        let tail = (*head).prev;
        (*node).prev = tail;
        (*node).next = head;
        (*tail).next = node;
        (*head).prev = node;
    }
}

/// A borrowed, DMA-mappable TX range, kept alive through synchronous completion.
pub(crate) struct DmaTx<'a>(&'a [u8]);

impl<'a> DmaTx<'a> {
    /// # Safety
    /// The bytes must reside in DMA-safe memory (e.g. devm_kmalloc), with
    /// no concurrent writes to their cache lines until the message completes.
    pub(crate) unsafe fn new(bytes: &'a [u8]) -> Self {
        Self(bytes)
    }
}

impl Borrowed<'_, spi_device> {
    /// One CS assertion per range. The caller supplies reusable descriptor
    /// storage, disjoint from the TX data. No part of an invalid list is sent.
    pub(crate) fn write_batch_tx_only<'a>(
        &self,
        storage: &mut [spi_transfer],
        chunks: impl Iterator<Item = DmaTx<'a>>,
    ) -> i32 {
        // 6.18.67 arm64 BTF bit 578, i.e. bit 2 at byte 72.
        const CS_CHANGE: u16 = 1 << 2;
        const SPI_DELAY_UNIT_NSECS: u8 = 1;
        let mut msg = core::mem::MaybeUninit::<spi_message>::uninit();
        let mut slots = storage.iter_mut();
        let mut chunks = chunks.peekable();
        let mut total = 0u32;
        // SAFETY: the list head and each distinct node remain at their final
        // address until spi_sync returns. The core maps the borrowed TX ranges.
        unsafe {
            spi_message_init(msg.as_mut_ptr());
            while let Some(DmaTx(tx)) = chunks.next() {
                let Some(slot) = slots.next() else {
                    return -(b::EMSGSIZE as i32);
                };
                if tx.is_empty() || !tx.as_ptr().cast::<u32>().is_aligned() {
                    return -(b::EINVAL as i32);
                }
                let Ok(len) = u32::try_from(tx.len()) else {
                    return -(b::EMSGSIZE as i32);
                };
                let Some(next) = total.checked_add(len) else {
                    return -(b::EMSGSIZE as i32);
                };
                total = next;
                // Clear stale SG mappings, RX, speed (inherit device), and
                // flags. A final cs_change would keep the chip selected.
                let x = core::ptr::from_mut(slot);
                x.write_bytes(0, 1);
                (*x).tx_buf = tx.as_ptr().cast();
                (*x).len = len;
                if chunks.peek().is_some() {
                    (*x).flags = CS_CHANGE;
                    // Zero ns skips the core's legacy 10 us default. MT6893
                    // programs the device's CS inactive time in hardware.
                    (*x).cs_change_delay.unit = SPI_DELAY_UNIT_NSECS;
                }
                spi_message_add_tail(x, msg.as_mut_ptr());
            }
            if total == 0 {
                return -(b::EINVAL as i32);
            }
            let rc = spi_sync(self.ptr(), msg.as_mut_ptr());
            if rc == 0 && (*msg.as_ptr()).actual_length != total {
                return -(b::EIO as i32);
            }
            rc
        }
    }

    pub(crate) fn write_then_read(&self, tx: &[u8], rx: &mut [u8]) -> i32 {
        // The SPI core adds both lengths in unsigned int arithmetic.
        if tx.len() + rx.len() > u32::MAX as usize {
            return -(b::EMSGSIZE as i32);
        }
        unsafe {
            spi_write_then_read(
                self.ptr(),
                tx.as_ptr().cast(),
                tx.len() as u32,
                rx.as_mut_ptr().cast(),
                rx.len() as u32,
            )
        }
    }
}
