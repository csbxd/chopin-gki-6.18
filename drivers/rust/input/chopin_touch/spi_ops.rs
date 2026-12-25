// SPDX-License-Identifier: GPL-2.0-only
use crate::{
    hw_traits::{Delay, HwError, HwResult, SpiBus},
    kmi::spi::{self, spi_device, spi_message, spi_transfer},
};
use core::mem::MaybeUninit;
use kernel::bindings as b;

// Pinned in devm_kmalloc memory. Keep DMA away from the stack and from
// cache lines containing CPU-owned state, even for a three-byte page select.
#[repr(C)]
pub(super) struct Bus {
    tx: [u8; 256],
    rx: [u8; 256],
    pub(super) spi: *mut spi_device,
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
