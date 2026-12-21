//! The binding of `lib/pledge`, the engine library that lets addons talk to each other: hosts,
//! the guest registry, the package store, live peers and the engine's services. Wire values
//! remain JSON bytes; consumers choose their own serializer and domain types. The `pledge`
//! feature links the host library; `pledge-guest` links the guest core alone (for a native or
//! WASI guest) and offers only [`Guest`], the services and the errors.
#[cfg(feature = "pledge-download")]
pub mod download;
pub mod endpoint;
pub mod ffi;
#[cfg(feature = "pledge")]
mod json;
#[cfg(feature = "pledge")]
pub mod object;
#[cfg(feature = "pledge")]
pub mod peer;
#[cfg(feature = "pledge")]
pub mod resources;
#[cfg(feature = "pledge")]
pub mod store;

mod call;
mod error;
mod guest;
#[cfg(feature = "pledge")]
mod host;
#[cfg(feature = "pledge")]
mod registry;
mod services;

pub use call::{CallOptions, Cancellation};
use error::check;
pub use error::Error;
pub use guest::{Guest, GuestCall, GuestReply, Handler};
#[cfg(feature = "pledge")]
pub use host::{
    EventHook, Host, Observer, Policy, Process, Progress, ReverseAuthorize, ReverseCall,
    ReverseHandle, ReverseReply, Services,
};
#[cfg(feature = "pledge")]
pub use registry::{Endpoint, Registry, RegistrySource};
#[cfg(feature = "pledge")]
pub use services::{directory_digest, verify_artifacts};
pub use services::{service, sha256};

use std::{ffi::CString, ptr, slice, time::Duration};

fn cstring(s: &str) -> Result<CString, Error> {
    CString::new(s).map_err(|_| Error::INVALID)
}
fn milliseconds(d: Duration) -> Result<u32, Error> {
    if d.is_zero() || d.as_millis() > u32::MAX as u128 {
        return Err(Error::INVALID);
    }
    Ok(d.as_millis().max(1) as u32)
}
fn output(f: impl FnOnce(*mut ffi::Buffer) -> i32) -> Result<Vec<u8>, Error> {
    let mut b = ffi::Buffer {
        data: ptr::null_mut(),
        len: 0,
    };
    let status = f(&mut b);
    let result = if status != 0 {
        Err(Error(status))
    } else if b.len == 0 {
        Ok(Vec::new())
    } else {
        Ok(unsafe { slice::from_raw_parts(b.data, b.len) }.to_vec())
    };
    unsafe { ffi::ext_pledge_buffer_free(&mut b) };
    result
}
