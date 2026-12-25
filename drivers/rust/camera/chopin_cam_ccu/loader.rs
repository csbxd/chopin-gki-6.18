// SPDX-License-Identifier: GPL-2.0-only
//! The ISP owns runtime PM for both routes while ARC is awake. Pins and
//! coherent memory outlive POWER(0) without keeping the LARBs active.
use crate::{
    bus,
    cam_ccu::{Image, Port},
    hw_traits::{HwError as Error, HwResult as Result},
    kmi,
};
use core::{ffi::c_void, ptr, slice};
use kernel::bindings as b;

pub(crate) struct Provider(&'static bus::Camera);
impl Provider {
    fn get() -> Result<Self> {
        // A successful get pins the module and its immutable table until Drop.
        unsafe {
            bus::chopin_bus_cam_get()
                .as_ref()
                .map(Self)
                .ok_or(Error::NoDev)
        }
    }
    pub(crate) fn vote() -> Result<Self> {
        let p = Self::get()?;
        p.power(true)?;
        Ok(p)
    }
    pub(crate) fn power(&self, on: bool) -> Result {
        let rc = unsafe { (self.0.ccu_power)(on) };
        if rc < 0 {
            Err(Error::Errno(rc))
        } else {
            Ok(())
        }
    }
}
impl Drop for Provider {
    fn drop(&mut self) {
        unsafe { bus::chopin_bus_cam_put(self.0) }
    }
}
pub(crate) struct Pin {
    provider: Provider,
    buf: *mut c_void,
}
impl Pin {
    pub(crate) fn lookup(fd: i32) -> Result<(usize, u32, Self)> {
        let provider = Provider::get()?;
        let (mut buf, mut size, mut low) = (ptr::null_mut(), 0, 0);
        let rc = unsafe { (provider.0.ccu_lookup)(fd, &mut buf, &mut size, &mut low) };
        if rc < 0 {
            return Err(Error::Errno(rc));
        }
        Ok((size, low, Self { provider, buf }))
    }
}
impl Drop for Pin {
    fn drop(&mut self) {
        unsafe { (self.provider.0.ccu_put)(self.buf) }
    }
}
pub(crate) struct Allocation {
    dev: *mut b::device,
    cpu: *mut c_void,
    dma: u64,
    size: usize,
    _provider: Provider,
}
impl Allocation {
    pub(crate) fn new(port: Port, size: usize) -> Result<(u64, Self)> {
        let name = match port {
            Port::Code => c"xiaomi,k10a-ccu-ddr",
            Port::Control => c"xiaomi,k10a-ccu-ctrl",
        };
        let provider = Provider::get()?;
        let mut result = Err(Error::NoDev);
        kmi::platform::with_bound(name, |dev| unsafe {
            let mut dma = 0;
            let cpu = b::dma_alloc_attrs(dev.ptr(), size, &mut dma, b::GFP_KERNEL, 0);
            result = if cpu.is_null() {
                Err(Error::Errno(-12))
            } else {
                Ok((b::get_device(dev.ptr()), cpu, dma))
            };
        });
        let (dev, cpu, dma) = result?;
        let buf = Self {
            dev,
            cpu,
            dma,
            size,
            _provider: provider,
        };
        port.check(dma, size)?;
        Ok((dma, buf))
    }
    pub(crate) fn load(&mut self, image: &Image<'_>) -> Result {
        // The controller is stopped and the session mutex excludes other loads.
        image.external(unsafe { slice::from_raw_parts_mut(self.cpu.cast(), self.size) })
    }
}
impl Drop for Allocation {
    fn drop(&mut self) {
        unsafe {
            b::dma_free_attrs(self.dev, self.size, self.cpu, self.dma, 0);
            b::put_device(self.dev);
        }
    }
}
