//! Owns a native live-peer object. Wire values remain JSON bytes so host
//! policy and application data can use the application's existing serializer.
use crate::pledge::{check, ffi, Error};
use std::{
    ffi::{c_char, CStr},
    ptr, slice,
};

/// One directory, publication or client created by the described C interface.
/// Service events are polled and answered on threads chosen by the caller.
#[derive(Debug)]
pub struct Peer {
    handle: u64,
}

impl Peer {
    /// Opens a JSON configuration with `"object":"peer"` and its mode-specific
    /// fields. The C engine owns configuration and transport validation.
    pub fn open(configuration: &[u8]) -> Result<Self, Error> {
        let mut handle = 0;
        check(unsafe {
            ffi::ext_pledge_open(
                configuration.as_ptr().cast(),
                configuration.len(),
                &mut handle,
            )
        })?;
        Ok(Self { handle })
    }

    /// Starts a publication (input `{}`) or starts one client or directory
    /// operation. Poll `status` for the result.
    pub fn start(&self, input: &[u8]) -> Result<(), Error> {
        self.call(c"start", input).map(drop)
    }

    /// Returns the current state, including advertisement or exchange result
    /// once available.
    pub fn status(&self) -> Result<Vec<u8>, Error> {
        self.call(c"status", b"{}")
    }

    /// Polls for a bounded batch of native host events.
    pub fn events(&self, timeout_ms: u32, max: u32) -> Result<Vec<u8>, Error> {
        let input = format!(r#"{{"timeout_ms":{timeout_ms},"max":{max}}}"#);
        self.call(c"events", input.as_bytes())
    }

    /// Answers a pending event ticket using its result-style JSON reply.
    /// Approve a review or renewal with `{"ticket":…,"payload":null}`.
    pub fn answer(&self, reply: &[u8]) -> Result<(), Error> {
        self.call(c"answer", reply).map(drop)
    }

    /// Requests shutdown. Keep answering events until the object is closed
    /// for orderly withdrawal, then release the handle with `close`.
    pub fn stop(&self) -> Result<(), Error> {
        self.call(c"stop", b"{}").map(drop)
    }

    /// Releases this object, including native workers.
    pub fn close(mut self) -> Result<(), Error> {
        self.release()
    }

    fn call(&self, operation: &CStr, input: &[u8]) -> Result<Vec<u8>, Error> {
        let mut output: *mut c_char = ptr::null_mut();
        let mut len = 0;
        let status = unsafe {
            ffi::ext_pledge_call(
                self.handle,
                operation.as_ptr(),
                input.as_ptr().cast(),
                input.len(),
                &mut output,
                &mut len,
            )
        };
        let result = if status != 0 {
            Err(Error(status))
        } else if len == 0 {
            Ok(Vec::new())
        } else if !output.is_null() {
            Ok(unsafe { slice::from_raw_parts(output.cast(), len) }.to_vec())
        } else {
            Err(Error::PROTOCOL)
        };
        unsafe { ffi::ext_pledge_free(output.cast()) };
        result
    }

    fn release(&mut self) -> Result<(), Error> {
        let handle = std::mem::take(&mut self.handle);
        if handle == 0 {
            return Ok(());
        }
        check(unsafe { ffi::ext_pledge_close(handle) })
    }
}

impl Drop for Peer {
    fn drop(&mut self) {
        let _ = self.release();
    }
}
