// SPDX-License-Identifier: GPL-2.0-only
#![deny(unsafe_op_in_unsafe_fn)]
use crate::{
    hw_traits::{Delay, HwError, HwResult, SpiBus},
    kmi::{
        ffi::Borrowed,
        platform::devm_kzalloc,
        spi::{self, spi_device, spi_message, spi_transfer, DmaTx},
    },
    touch::{BatchBus, Controller, FwBatch},
};
use core::mem::MaybeUninit;
use kernel::bindings as b;

// Optional, zeroed once at probe. Never construct this on the kernel stack.
#[repr(C)]
struct Scratch {
    descriptors: [spi_transfer; FwBatch::TRANSFERS],
    batch: FwBatch,
}

// Pinned in devm_kmalloc memory. Keep DMA away from the stack and from
// cache lines containing CPU-owned state, even for a three-byte page select.
#[repr(C)]
pub(super) struct Bus {
    tx: [u8; 256],
    rx: [u8; 256],
    pub(super) spi: *mut spi_device,
    scratch: *mut Scratch,
    pub(super) failed: bool,
    pub(super) retried: bool,
}

impl Bus {
    // SAFETY: probe owns this zeroed Bus and a live SPI device.
    pub(super) unsafe fn init(&mut self, spi: *mut spi_device) {
        self.spi = spi;
        self.scratch = unsafe {
            devm_kzalloc(
                &raw mut (*spi).dev,
                core::mem::size_of::<Scratch>(),
                b::GFP_KERNEL,
            )
            .cast()
        };
    }

    pub(super) fn start(&mut self, chip: &mut Controller, image: &[u8]) -> HwResult {
        self.retried = false;
        // SAFETY: devres owns this separate allocation through remove. Probe
        // or the panel I/O lock serializes all uses of the bus and scratch.
        if let Some(scratch) = unsafe { self.scratch.as_mut() } {
            return chip.start_batched(self, image, &mut scratch.batch, |bus, batch| {
                // SAFETY: every range lies in the devm allocation and stays
                // immutable through spi_sync. No DMA ever targets the stack.
                let spi = unsafe { Borrowed::new(bus.spi) };
                let chunks = batch.transfers().map(|tx| unsafe { DmaTx::new(tx) });
                let rc = spi.write_batch_tx_only(&mut scratch.descriptors, chunks);
                if rc != 0 {
                    return Err(HwError::Errno(rc));
                }
                Ok(())
            });
        }
        chip.start(self, image)
    }
}

pub(super) fn diagnose(_chip: &Controller) {
    crate::kmi::profile::lab_info!(
        "NT36672C panel={} pid_ok={} stage={} reset={} flags={} golden={} results={}\n",
        _chip.firmware as u32,
        u32::from(_chip.pid == [0x52, 0x59]),
        u32::from(_chip.stage),
        u32::from(_chip.reset_state),
        u32::from(_chip.crc_flags),
        u64::from_le_bytes(_chip.golden) as usize,
        u64::from_le_bytes(_chip.results) as usize
    );
}

impl BatchBus for Bus {
    fn failed_start(&self, chip: &Controller) {
        diagnose(chip);
    }
    fn batch_enabled(&self) -> bool {
        !self.failed
    }

    fn disable_batch(&mut self) {
        self.retried = true;
        self.failed = true;
    }
}

impl SpiBus for Bus {
    fn transfer(&mut self, tx: &[u8], rx: &mut [u8]) -> HwResult {
        if tx.len() != rx.len() || tx.is_empty() || tx.len() > self.tx.len() {
            return Err(HwError::Invalid);
        }
        let len = tx.len();
        self.tx[..len].copy_from_slice(tx);
        let mut msg = MaybeUninit::<spi_message>::zeroed();
        let mut xfer = MaybeUninit::<spi_transfer>::zeroed();
        // SAFETY: the I/O mutex owns both buffers through synchronous completion.
        unsafe {
            spi::spi_message_init(msg.as_mut_ptr());
            let x = xfer.as_mut_ptr();
            (*x).tx_buf = self.tx.as_ptr().cast();
            (*x).rx_buf = self.rx.as_mut_ptr().cast();
            (*x).len = len as u32;
            spi::spi_message_add_tail(x, msg.as_mut_ptr());
            let rc = spi::spi_sync(self.spi, msg.as_mut_ptr());
            if rc == 0 && (*msg.as_ptr()).actual_length != len as u32 {
                return Err(HwError::Io);
            }
            if rc != 0 {
                return Err(HwError::Errno(rc));
            }
        }
        rx.copy_from_slice(&self.rx[..len]);
        Ok(())
    }
}
impl Delay for Bus {
    fn delay_us(&mut self, us: u32) {
        unsafe { b::msleep(us.div_ceil(1000)) }
    }
}
