//! What every blocking operation takes: a time limit and an optional cancellation.
use crate::pledge::{check, ffi, Error};
use std::{ptr, time::Duration};
#[cfg(feature = "pledge")]
use {crate::pledge::milliseconds, std::mem::size_of};
pub struct Cancellation(pub(crate) *mut std::ffi::c_void);
// The C signal is atomic. Its lifetime is pinned by borrowed CallOptions.
unsafe impl Send for Cancellation {}
unsafe impl Sync for Cancellation {}
impl Cancellation {
    pub fn new() -> Result<Self, Error> {
        let mut p = ptr::null_mut();
        check(unsafe { ffi::ext_pledge_cancel_create(&mut p) })?;
        Ok(Self(p))
    }
    pub fn cancel(&self) {
        unsafe { ffi::ext_pledge_cancel_signal(self.0) }
    }
    pub fn is_canceled(&self) -> bool {
        unsafe { ffi::ext_pledge_cancel_is_signaled(self.0) != 0 }
    }
}
impl Drop for Cancellation {
    fn drop(&mut self) {
        unsafe { ffi::ext_pledge_cancel_destroy(self.0) }
    }
}
#[derive(Clone, Copy)]
pub struct CallOptions<'a> {
    pub timeout: Duration,
    pub cancel: Option<&'a Cancellation>,
}
impl Default for CallOptions<'_> {
    fn default() -> Self {
        Self {
            timeout: Duration::from_secs(30),
            cancel: None,
        }
    }
}
#[cfg(feature = "pledge")]
impl CallOptions<'_> {
    pub(crate) fn raw(&self) -> Result<ffi::Call, Error> {
        Ok(ffi::Call {
            struct_size: size_of::<ffi::Call>() as u32,
            timeout_ms: milliseconds(self.timeout)?,
            cancel: self.cancel.map_or(ptr::null(), |s| s.0),
            value: ptr::null_mut(),
        })
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn cancellation() {
        let c = Cancellation::new().unwrap();
        assert!(!c.is_canceled());
        c.cancel();
        assert!(c.is_canceled());
    }
}
