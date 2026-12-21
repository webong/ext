//! A guest on the engine's typed author API (`ext_pledge_guest_*`): the engine validates and
//! dispatches each request and a Rust handler answers it. It stays on that API, not the described
//! interface, because the `pledge-guest` feature links the guest core alone.
use crate::pledge::{check, ffi, milliseconds, output, CallOptions, Cancellation, Error};
use std::{
    ffi::c_void,
    mem::size_of,
    panic::{catch_unwind, AssertUnwindSafe},
    ptr, slice,
    time::Duration,
};
pub struct GuestCall<'a> {
    pub request: &'a [u8],
    pub remaining: Duration,
    pub cancel: Option<&'a Cancellation>,
}
pub enum GuestReply {
    Payload(Vec<u8>),
    PublicError(Vec<u8>),
}
pub type Handler = Box<dyn for<'a> Fn(GuestCall<'a>) -> Result<GuestReply, Error> + Send + Sync>;
struct Dispatch {
    handler: Handler,
}
pub struct Guest {
    raw: *mut c_void,
    _handler: Box<Dispatch>,
}
unsafe impl Send for Guest {}
unsafe impl Sync for Guest {}
unsafe extern "C" fn handle(
    user: *mut c_void,
    call_user: *mut c_void,
    p: *const u8,
    n: usize,
    ms: u32,
    emit: ffi::GuestEmit,
    sink: *mut c_void,
) -> i32 {
    catch_unwind(AssertUnwindSafe(|| {
        let handler = &*user.cast::<Dispatch>();
        let options = &*call_user.cast::<CallOptions<'_>>();
        if options.cancel.is_some_and(Cancellation::is_canceled) {
            return 12;
        }
        let result = (handler.handler)(GuestCall {
            request: slice::from_raw_parts(p, n),
            remaining: Duration::from_millis(ms as u64),
            cancel: options.cancel,
        });
        if options.cancel.is_some_and(Cancellation::is_canceled) {
            return 12;
        }
        match result {
            Ok(GuestReply::Payload(v)) => emit(sink, 0, v.as_ptr(), v.len()),
            Ok(GuestReply::PublicError(v)) => emit(sink, 1, v.as_ptr(), v.len()),
            Err(e) => e.0,
        }
    }))
    .unwrap_or(7)
}
impl Guest {
    pub fn new(descriptor: &[u8], max_call: Duration, handler: Handler) -> Result<Self, Error> {
        let mut handler = Box::new(Dispatch { handler });
        let o = ffi::GuestOptions {
            abi_version: 2,
            struct_size: size_of::<ffi::GuestOptions>() as u32,
            descriptor: descriptor.as_ptr(),
            descriptor_len: descriptor.len(),
            max_call_ms: milliseconds(max_call)?,
            user: (&mut *handler as *mut Dispatch).cast(),
            handle,
        };
        let mut raw = ptr::null_mut();
        check(unsafe { ffi::ext_pledge_guest_create(&o, &mut raw) })?;
        Ok(Self {
            raw,
            _handler: handler,
        })
    }
    pub fn descriptor(&self) -> Result<Vec<u8>, Error> {
        output(|out| unsafe { ffi::ext_pledge_guest_descriptor(self.raw, out) })
    }
    pub fn invoke(&self, request: &[u8], options: CallOptions<'_>) -> Result<Vec<u8>, Error> {
        let ms = milliseconds(options.timeout)?;
        output(|out| unsafe {
            ffi::ext_pledge_guest_invoke(
                self.raw,
                request.as_ptr(),
                request.len(),
                ms,
                (&options as *const CallOptions<'_>).cast_mut().cast(),
                out,
            )
        })
    }
}
impl Drop for Guest {
    fn drop(&mut self) {
        unsafe { ffi::ext_pledge_guest_destroy(self.raw) }
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::pledge::service;
    const DESCRIPTOR: &[u8] = include_bytes!("../../../../lib/pledge/testdata/v1/descriptor.json");
    // A request that does not match the descriptor is answered by the engine, for every binding, as a
    // public invalid_request response that echoes its id; one with no usable id, or that is not a
    // request, is a failed call (EXT_PLEDGE_INVALID, status 1). The handler is never called for either.
    #[test]
    fn malformed_requests() {
        use std::sync::atomic::{AtomicUsize, Ordering};
        use std::sync::Arc;
        let called = Arc::new(AtomicUsize::new(0));
        let counter = called.clone();
        let g = Guest::new(
            DESCRIPTOR,
            Duration::from_secs(1),
            Box::new(move |_| {
                counter.fetch_add(1, Ordering::SeqCst);
                Ok(GuestReply::Payload(b"7".to_vec()))
            }),
        )
        .unwrap();
        let request = |id: &str, operation: &str, deadline: &str| {
            format!(
                "{{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"{id}\",\"plugin\":{{\"id\":\"ext/conformance\",\"revision\":\"fixture-1\"}},\"contract\":{{\"name\":\"ext.conformance\",\"version\":\"v1\"}},\"operation\":\"{operation}\"{deadline}}}"
            )
        };
        let deadline = ",\"deadline\":\"2099-01-01T00:00:00Z\"";
        let answered = g
            .invoke(
                request("1", "echo", deadline).as_bytes(),
                CallOptions::default(),
            )
            .unwrap();
        assert!(String::from_utf8_lossy(&answered).contains("\"payload\":7"));
        for bad in [
            request("1", "nope", deadline),
            request("1", "echo", ""),
            request("1", "echo", deadline).replace("ext.io.pc/v1", "ext.plugin/v2"),
        ] {
            called.store(0, Ordering::SeqCst);
            let reply = g.invoke(bad.as_bytes(), CallOptions::default()).unwrap();
            let text = String::from_utf8_lossy(&reply);
            assert!(
                text.contains("\"id\":\"1\"")
                    && text.contains("\"code\":\"invalid_request\"")
                    && !text.contains("\"payload\"")
                    && called.load(Ordering::SeqCst) == 0,
                "{bad}: {text}"
            );
        }
        for bad in [
            String::new(),
            "{".to_string(),
            "[]".to_string(),
            "{}".to_string(),
            request("", "echo", deadline),
            request("-bad", "echo", deadline),
        ] {
            called.store(0, Ordering::SeqCst);
            assert_eq!(
                g.invoke(bad.as_bytes(), CallOptions::default()),
                Err(Error(1)),
                "{bad}"
            );
            assert_eq!(called.load(Ordering::SeqCst), 0);
        }
    }
    #[test]
    fn guest() {
        let g = Guest::new(
            DESCRIPTOR,
            Duration::from_secs(1),
            Box::new(|_| Ok(GuestReply::Payload(b"7".to_vec()))),
        )
        .unwrap();
        assert!(service(
            "descriptor.match",
            format!(
                "{{\"selected\":{},\"actual\":{}}}",
                String::from_utf8_lossy(DESCRIPTOR),
                String::from_utf8_lossy(&g.descriptor().unwrap())
            )
            .as_bytes()
        )
        .is_ok());
    }
}
