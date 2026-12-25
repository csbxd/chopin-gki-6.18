// SPDX-License-Identifier: GPL-2.0-only
use core::{ffi::c_void, marker::PhantomData};
use kernel::bindings as b;

/// A single word of MMIO with readl/writel ordering.
pub(crate) struct Register<'a>(*mut c_void, PhantomData<&'a ()>);

impl<'a> Register<'a> {
    /// # Safety
    /// `addr` is an aligned, mapped register for `'a`; accesses must be
    /// permitted by the device and serialized as required by its driver.
    pub(crate) unsafe fn new(addr: *mut c_void) -> Self {
        Self(addr, PhantomData)
    }

    pub(crate) fn read(&self) -> u32 {
        unsafe { b::readl(self.0) }
    }

    /// # Safety
    /// The device must permit a write of this value.
    pub(crate) unsafe fn write(&self, value: u32) {
        unsafe { b::writel(value, self.0) }
    }
}

/// Word accesses within a driver-owned, little-endian MMIO window.
pub(crate) struct MmioRegion<'a> {
    base: *mut c_void,
    size: usize,
    lifetime: PhantomData<&'a ()>,
}

impl<'a> MmioRegion<'a> {
    /// # Safety
    /// The aligned mapping must span `size` bytes for `'a`. The driver must
    /// permit and serialize word accesses (including writes) in this window.
    pub(crate) unsafe fn new(base: *mut c_void, size: usize) -> Self {
        Self {
            base,
            size,
            lifetime: PhantomData,
        }
    }

    fn word(&self, off: usize) -> Result<Register<'_>, i32> {
        if off & 3 != 0 || off.checked_add(4).is_none_or(|end| end > self.size) {
            return Err(-(b::EINVAL as i32));
        }
        // SAFETY: the full aligned word lies inside the borrowed mapping.
        Ok(unsafe { Register::new(self.base.add(off)) })
    }

    pub(crate) fn read32(&self, off: usize) -> Result<u32, i32> {
        Ok(self.word(off)?.read())
    }

    pub(crate) fn write32(&self, off: usize, val: u32) -> Result<(), i32> {
        // SAFETY: writes to the checked word are covered by `new`.
        unsafe { self.word(off)?.write(val) };
        Ok(())
    }

    pub(crate) fn update32(&self, off: usize, mask: u32, val: u32) -> Result<(), i32> {
        self.write32(off, (self.read32(off)? & !mask) | (val & mask))
    }

    /// At most `tries` reads; busy-wait only between unsuccessful samples.
    pub(crate) fn poll_until(
        &self,
        off: usize,
        mask: u32,
        want: u32,
        step_us: u32,
        tries: u32,
    ) -> Result<u32, i32> {
        let word = self.word(off)?;
        for left in (0..tries).rev() {
            let value = word.read();
            if value & mask == want {
                return Ok(value);
            }
            if left != 0 && step_us != 0 {
                unsafe { b::__udelay(step_us as _) };
            }
        }
        Err(-(b::ETIMEDOUT as i32))
    }
}
