// SPDX-License-Identifier: GPL-2.0-only
//! Linux transport for the fuel gauge.
use crate::{
    hw_traits::{Delay, HwError, HwResult, I2cBus},
    kmi::i2c::{i2c_client, i2c_msg, i2c_transfer},
};

pub(super) struct Client(pub(super) *mut i2c_client);
pub(super) struct Sleep;

impl Delay for Sleep {
    fn delay_us(&mut self, us: u32) {
        unsafe { kernel::bindings::msleep(us.div_ceil(1000)) }
    }
}

impl I2cBus for Client {
    fn write_read(&mut self, addr: u16, tx: &[u8], rx: &mut [u8]) -> HwResult {
        // SAFETY: probe or a locked gauge callback pins the client. The
        // adapter finishes both phases synchronously. Do not set DMA_SAFE
        // on these stack buffers. Only the read message may be written.
        if addr != unsafe { (*self.0).addr } || tx.is_empty() {
            return Err(HwError::Invalid);
        }
        let mut msgs = [
            i2c_msg {
                addr,
                flags: 0,
                len: tx.len().try_into().map_err(|_| HwError::Invalid)?,
                buf: tx.as_ptr().cast_mut(),
            },
            i2c_msg {
                addr,
                flags: 1,
                len: rx.len().try_into().map_err(|_| HwError::Invalid)?,
                buf: rx.as_mut_ptr(),
            },
        ];
        let count = if rx.is_empty() { 1 } else { 2 };
        let rc = unsafe { i2c_transfer((*self.0).adapter, msgs.as_mut_ptr(), count) };
        if rc < 0 {
            Err(HwError::Errno(rc))
        } else if rc != count {
            Err(HwError::Io)
        } else {
            Ok(())
        }
    }
}
