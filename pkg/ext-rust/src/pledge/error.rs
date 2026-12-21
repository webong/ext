//! The engine's status codes, as one error type.
use crate::pledge::ffi;
use std::{ffi::CStr, fmt};
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Error(pub i32);
impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        unsafe {
            write!(
                f,
                "{}",
                CStr::from_ptr(ffi::ext_pledge_host_status_string(self.0)).to_string_lossy()
            )
        }
    }
}
impl std::error::Error for Error {}
impl Error {
    pub const INVALID: Error = Error(1);
    pub const DENIED: Error = Error(2);
    /// A digest, identity or contract differs from what was expected.
    pub const MISMATCH: Error = Error(3);
    /// What was asked for is not offered: a package that does not serve a contract or has no
    /// entrypoint that fits.
    pub const UNSUPPORTED: Error = Error(4);
    /// The object is closed, or failed: it serves no more calls.
    pub const CLOSED: Error = Error(5);
    pub const TIMEOUT: Error = Error(6);
    /// What was asked for is not there: a package that is not installed.
    pub const NOT_FOUND: Error = Error(10);
    /// The call was canceled.
    pub const CANCELED: Error = Error(12);
    /// Done out of order: a host changed after it was opened.
    pub const SEQUENCE: Error = Error(15);
    /// The peer broke the framing rules (a frame that is not valid, or that the
    /// call did not allow); the session is closed.
    pub const PROTOCOL: Error = Error(16);
    /// A time has run out: an endpoint whose expiry is already past.
    pub const EXPIRED: Error = Error(17);
    /// What was to be created is already there: a package already installed.
    pub const EXISTS: Error = Error(18);
    /// A file or directory that is not there: a package source, its manifest or an artifact it lists.
    pub const MISSING: Error = Error(19);
}
pub(crate) fn check(s: i32) -> Result<(), Error> {
    if s == 0 {
        Ok(())
    } else {
        Err(Error(s))
    }
}
