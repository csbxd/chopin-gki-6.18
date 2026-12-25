// SPDX-License-Identifier: GPL-2.0-only
//! Android 17 UFS/SCSI KMI types absent from kernel::bindings.
use super::{Buffer, Frame, FRAME};
use core::{ffi::c_void, ptr};
use kernel::bindings as b;

pub(super) use super::kmi::storage::ufs_hba;
use super::{kmi::storage::ScsiExecArgs, rpmb};

unsafe extern "C" {
    fn ufshcd_read_desc_param(
        hba: *mut c_void,
        desc: u32,
        index: i32,
        offset: u8,
        buf: *mut u8,
        len: u8,
    ) -> i32;
    fn scsi_device_lookup(host: *mut c_void, channel: u32, id: u32, lun: u64) -> *mut c_void;
    fn scsi_device_put(sdev: *mut c_void);
    fn scsi_autopm_get_device(sdev: *mut c_void) -> i32;
    fn scsi_autopm_put_device(sdev: *mut c_void);
    fn scsi_execute_cmd(
        sdev: *mut c_void,
        cmd: *const u8,
        op: u32,
        buf: *mut c_void,
        len: u32,
        timeout: i32,
        retries: i32,
        args: *const ScsiExecArgs,
    ) -> i32;
}

/// Caller holds a powered, initialized HBA.
pub(super) unsafe fn geometry(hba: *mut ufs_hba) -> Result<u8, i32> {
    let mut limit = 0;
    // QUERY_DESC_IDN_GEOMETRY, GEOMETRY_DESC_PARAM_RPMB_RW_SIZE.
    let rc = unsafe { ufshcd_read_desc_param(hba.cast(), 7, 0, 0x17, &mut limit, 1) };
    if rc == 0 {
        Ok(limit)
    } else {
        Err(rc)
    }
}

pub(super) struct Lun(*mut c_void);

impl Lun {
    /// Host must be live during lookup. The returned object owns SCSI and PM references.
    pub(super) unsafe fn get(host: *mut c_void) -> Result<Self, i32> {
        // SCSI_W_LUN_BASE | (UFS_UPIU_RPMB_WLUN & ~UFS_UPIU_WLUN_ID)
        let sdev = unsafe { scsi_device_lookup(host, 0, 0, 0xc144) };
        if sdev.is_null() {
            return Err(-(b::ENODEV as i32));
        }
        let rc = unsafe { scsi_autopm_get_device(sdev) };
        if rc < 0 {
            unsafe { scsi_device_put(sdev) };
            return Err(rc);
        }
        Ok(Self(sdev))
    }

    // Retry only the failed command, never an authenticated transaction.
    // scsi_execute_cmd may clear residual bytes on OUT, so restore each attempt.
    fn command(
        &self,
        dma: &mut Buffer,
        request: Option<&[Frame]>,
        bytes: usize,
    ) -> Result<(), i32> {
        const REQ_OP_DRV_IN: u32 = 34;
        const REQ_OP_DRV_OUT: u32 = 35;
        let op = if request.is_some() {
            REQ_OP_DRV_OUT
        } else {
            REQ_OP_DRV_IN
        };
        let cdb = rpmb::cdb(request.is_some(), bytes)?;
        if bytes > dma.1 || request.is_some_and(|src| core::mem::size_of_val(src) < bytes) {
            return Err(super::INVALID);
        }
        for _ in 0..3 {
            let mut sense = [0u8; 8];
            let mut resid = 0;
            let args = ScsiExecArgs {
                sense: ptr::null_mut(),
                sense_len: 0,
                sshdr: &mut sense,
                req_flags: 0,
                scmd_flags: 0,
                resid: &mut resid,
                failures: ptr::null_mut(),
            };
            // SAFETY: transfer sizes are whole frames within the buffers
            // allocated by exchange. OUT is copied from the original request.
            let rc = unsafe {
                if let Some(frames) = request {
                    ptr::copy_nonoverlapping(frames.as_ptr().cast::<u8>(), dma.0, bytes);
                } else {
                    ptr::write_bytes(dma.0, 0, bytes);
                }
                scsi_execute_cmd(
                    self.0,
                    cdb.as_ptr(),
                    op,
                    dma.0.cast(),
                    bytes as u32,
                    (30 * b::CONFIG_HZ) as i32,
                    0,
                    &args,
                )
            };
            if rc < 0 {
                return Err(rc);
            }
            if rc == 0 && resid == 0 {
                return Ok(());
            }
            // SAM_STAT_CHECK_CONDITION with valid UNIT_ATTENTION.
            if rc & 0xff00fe != 2 || sense[0] & 0x70 != 0x70 || sense[1] != 6 {
                break;
            }
        }
        Err(-(b::EIO as i32))
    }

    /// Exchange one request and its response; preserve remaining MiTEE frames.
    pub(super) fn exchange(&self, frames: &mut [Frame]) -> Result<(), i32> {
        let plan = rpmb::plan(frames)?;
        let mut dma = Buffer::new(core::mem::size_of_val(frames))?;
        self.command(&mut dma, Some(frames), plan.tx)?;
        if plan.result {
            self.command(
                &mut dma,
                Some(core::slice::from_ref(&rpmb::RESULT_READ)),
                FRAME,
            )?;
        }
        let rx = plan.rx;
        self.command(&mut dma, None, rx)?;
        unsafe { ptr::copy_nonoverlapping(dma.0, frames.as_mut_ptr().cast(), rx) };
        Ok(())
    }
}

impl Drop for Lun {
    fn drop(&mut self) {
        unsafe {
            scsi_autopm_put_device(self.0);
            scsi_device_put(self.0);
        }
    }
}
