// SPDX-License-Identifier: GPL-2.0-only
//! Owned procfs subtrees with static, single-record control files.
use core::{
    ffi::{c_char, c_void, CStr},
    ptr,
};
use kernel::bindings as b;

type Entry = b::proc_dir_entry;

// proc_ops is absent from bindgen. Android 17 6.18.67 arm64 BTF with
// CONFIG_COMPAT, checked independently in kmi_smoke/oracle.c.
#[repr(C)]
pub(crate) struct proc_ops {
    proc_flags: u32,
    pub(crate) proc_open: Option<unsafe extern "C" fn(*mut b::inode, *mut b::file) -> i32>,
    pub(crate) proc_read:
        Option<unsafe extern "C" fn(*mut b::file, *mut c_char, usize, *mut i64) -> isize>,
    proc_read_iter: usize,
    pub(crate) proc_write:
        Option<unsafe extern "C" fn(*mut b::file, *const c_char, usize, *mut i64) -> isize>,
    pub(crate) proc_lseek: Option<unsafe extern "C" fn(*mut b::file, i64, i32) -> i64>,
    pub(crate) proc_release: Option<unsafe extern "C" fn(*mut b::inode, *mut b::file) -> i32>,
    proc_poll: usize,
    proc_ioctl: usize,
    proc_compat_ioctl: usize,
    proc_mmap: usize,
    proc_get_unmapped_area: usize,
}
layout!(proc_ops, 96, proc_flags: 0, proc_open: 8, proc_read: 16, proc_read_iter: 24,
    proc_write: 32, proc_lseek: 40, proc_release: 48, proc_poll: 56, proc_ioctl: 64,
    proc_compat_ioctl: 72, proc_mmap: 80, proc_get_unmapped_area: 88);

#[allow(improper_ctypes)]
unsafe extern "C" {
    pub(crate) fn proc_mkdir(name: *const c_char, parent: *mut Entry) -> *mut Entry;
    pub(crate) fn proc_create_data(
        name: *const c_char,
        mode: u16,
        parent: *mut Entry,
        ops: *const proc_ops,
        data: *mut c_void,
    ) -> *mut Entry;
    pub(crate) fn proc_remove(root: *mut Entry);
}

/// Borrowed only during single_open's show callback. Keep varargs and format
/// strings paired, with no user-controlled formats or unbounded reads.
pub(crate) struct Seq(*mut b::seq_file);
impl Seq {
    pub(crate) fn newline(&mut self) {
        unsafe { b::seq_printf(self.0, c"\n".as_ptr()) }
    }
    pub(crate) fn integer(&mut self, value: i32) {
        unsafe { b::seq_printf(self.0, c"%d\n".as_ptr(), value) }
    }
    pub(crate) fn field(&mut self, name: &CStr, value: i32) {
        unsafe { b::seq_printf(self.0, c"%s%d".as_ptr(), name.as_ptr(), value) }
    }
    pub(crate) fn hex_line(&mut self, name: &CStr, value: u32) {
        unsafe { b::seq_printf(self.0, c"%s0x%x\n".as_ptr(), name.as_ptr(), value) }
    }
}

/// A static descriptor is the only data pointer passed through procfs.
pub(crate) struct File {
    pub(crate) tag: u8,
    pub(crate) show: fn(u8, &mut Seq) -> i32,
    pub(crate) write: fn(u8, &[u8]) -> i32,
}

unsafe extern "C" fn show(m: *mut b::seq_file, _: *mut c_void) -> i32 {
    // SAFETY: open forwarded the immutable File to single_open.
    let file = unsafe { &*(*m).private.cast::<File>() };
    (file.show)(file.tag, &mut Seq(m))
}
unsafe extern "C" fn open(inode: *mut b::inode, file: *mut b::file) -> i32 {
    // SAFETY: pde_data(inode) is i_private on this GKI.
    unsafe { b::single_open(file, Some(show), (*inode).i_private) }
}
unsafe extern "C" fn write(
    file: *mut b::file,
    user: *const c_char,
    count: usize,
    _: *mut i64,
) -> isize {
    let mut storage = [0u8; 31];
    let Some(buf) = storage.get_mut(..count).filter(|s| !s.is_empty()) else {
        return -(b::EINVAL as isize);
    };
    // SAFETY: procfs pins the open single record through the callback.
    let desc = unsafe {
        if b::copy_from_user(buf.as_mut_ptr().cast(), user.cast(), count) != 0 {
            return -(b::EFAULT as isize);
        }
        &*(*(*file).private_data.cast::<b::seq_file>())
            .private
            .cast::<File>()
    };
    let rc = (desc.write)(desc.tag, buf);
    if rc < 0 {
        rc as isize
    } else {
        count as isize
    }
}
static OPS: proc_ops = proc_ops {
    proc_flags: 0,
    proc_open: Some(open),
    proc_read: Some(b::seq_read),
    proc_read_iter: 0,
    proc_write: Some(write),
    proc_lseek: Some(b::seq_lseek),
    proc_release: Some(b::single_release),
    proc_poll: 0,
    proc_ioctl: 0,
    proc_compat_ioctl: 0,
    proc_mmap: 0,
    proc_get_unmapped_area: 0,
};

/// Owns the entire subtree. Drop in sleepable context, outside locks needed
/// by the callbacks. proc_remove recursively drains files, including openers.
pub(crate) struct Tree(*mut Entry);
pub(crate) struct Dir<'a>(*mut Entry, &'a Tree);
fn checked(entry: *mut Entry) -> Result<*mut Entry, i32> {
    if entry.is_null() {
        Err(-(b::ENOMEM as i32))
    } else {
        Ok(entry)
    }
}
impl Tree {
    pub(crate) fn new(name: &CStr) -> Result<Self, i32> {
        checked(unsafe { proc_mkdir(name.as_ptr(), ptr::null_mut()) }).map(Self)
    }
    pub(crate) fn root(&self) -> Dir<'_> {
        Dir(self.0, self)
    }
}
impl Drop for Tree {
    fn drop(&mut self) {
        unsafe { proc_remove(self.0) }
    }
}
impl<'a> Dir<'a> {
    pub(crate) fn mkdir(&self, name: &CStr) -> Result<Self, i32> {
        checked(unsafe { proc_mkdir(name.as_ptr(), self.0) }).map(|dir| Self(dir, self.1))
    }
    pub(crate) fn create(&self, name: &CStr, mode: u16, file: &'static File) -> Result<(), i32> {
        // SAFETY: parent lifetime is bounded by Tree. Both callback table
        // and descriptor remain immutable until removal drains all users.
        checked(unsafe {
            proc_create_data(
                name.as_ptr(),
                mode,
                self.0,
                &OPS,
                ptr::from_ref(file).cast_mut().cast(),
            )
        })
        .map(|_| ())
    }
}
