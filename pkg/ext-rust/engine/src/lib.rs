//! Rust ownership and callback bindings for the ext C engine. Wire values remain
//! JSON bytes; consumers choose their own serializer and domain types. Requires
//! ABI v2, currently Linux/macOS. No Go runtime or Rust protocol engine is linked.
#[cfg(all(feature = "download", not(feature = "guest-only")))]
pub mod download;
pub mod endpoint;
pub mod ffi;
#[cfg(not(feature = "guest-only"))]
mod json;
#[cfg(not(feature = "guest-only"))]
pub mod object;
#[cfg(not(feature = "guest-only"))]
pub mod peer;
#[cfg(not(feature = "guest-only"))]
pub mod resources;
#[cfg(not(feature = "guest-only"))]
pub mod store;
use std::{
    ffi::{c_void, CStr, CString},
    fmt,
    mem::size_of,
    panic::{catch_unwind, AssertUnwindSafe},
    ptr, slice,
    time::Duration,
};
#[cfg(not(feature = "guest-only"))]
use std::{
    sync::{Arc, Mutex},
    thread,
};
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
fn check(s: i32) -> Result<(), Error> {
    if s == 0 {
        Ok(())
    } else {
        Err(Error(s))
    }
}
fn cstring(s: &str) -> Result<CString, Error> {
    CString::new(s).map_err(|_| Error(1))
}
fn milliseconds(d: Duration) -> Result<u32, Error> {
    if d.is_zero() || d.as_millis() > u32::MAX as u128 {
        return Err(Error(1));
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
pub struct Cancellation(*mut c_void);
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
#[cfg(not(feature = "guest-only"))]
impl CallOptions<'_> {
    fn raw(&self) -> Result<ffi::Call, Error> {
        Ok(ffi::Call {
            struct_size: size_of::<ffi::Call>() as u32,
            timeout_ms: milliseconds(self.timeout)?,
            cancel: self.cancel.map_or(ptr::null(), |s| s.0),
            value: ptr::null_mut(),
        })
    }
}
#[cfg(not(feature = "guest-only"))]
pub type Policy = Box<dyn Fn(&[u8]) -> Result<(), Error> + Send + Sync>;
#[cfg(not(feature = "guest-only"))]
pub type Observer = Box<dyn Fn(&[u8]) + Send + Sync>;
/// Receives the JSON of one progress event.
#[cfg(not(feature = "guest-only"))]
pub type EventHook<'a> = dyn Fn(&[u8]) + Sync + 'a;
/// Progress events of one call. A zero rate uses the default (50 events and 65536
/// bytes of text per second, with a burst of twice that); the rate travels to the
/// plugin in the request, so both ends apply the same one.
#[cfg(not(feature = "guest-only"))]
#[derive(Default)]
pub struct Progress<'a> {
    pub events_per_second: u32,
    pub bytes_per_second: u32,
    /// Receives the JSON of one event, in order, on the host's dispatcher thread, and
    /// never after the call returns. It must be quick and must not reenter the host.
    pub on_event: Option<&'a EventHook<'a>>,
}
/// One reverse request, borrowed for the hook that serves it. `request` is the
/// JSON of the request (apiVersion, id, plugin, contract, operation, surface,
/// deadline, payload and, for a call-scoped request, parent).
#[cfg(not(feature = "guest-only"))]
pub struct ReverseCall<'a> {
    pub request: &'a [u8],
    /// The time left to this reverse call.
    pub remaining: Duration,
    deadline: std::time::Instant,
    driver: &'a object::Driver,
}
#[cfg(not(feature = "guest-only"))]
impl ReverseCall<'_> {
    /// Set when the time left runs out and when the host closes; the answer is then
    /// discarded. A hook polls it and stops early.
    pub fn is_canceled(&self) -> bool {
        self.driver.is_closing() || std::time::Instant::now() >= self.deadline
    }
}
/// A hook's answer to a reverse request: a payload (empty means null) or a public
/// error, the JSON of a RemoteError. Any other failure is private and reaches
/// the plugin as `operation_failed`.
#[cfg(not(feature = "guest-only"))]
pub enum ReverseReply {
    Payload(Vec<u8>),
    PublicError(Vec<u8>),
}
#[cfg(not(feature = "guest-only"))]
pub type ReverseAuthorize = Box<dyn for<'a> Fn(ReverseCall<'a>) -> Result<(), Error> + Send + Sync>;
#[cfg(not(feature = "guest-only"))]
pub type ReverseHandle =
    Box<dyn for<'a> Fn(ReverseCall<'a>) -> Result<ReverseReply, Error> + Send + Sync>;
/// What a host offers its plugin: the host operations the plugin's descriptor
/// lists under `reverse`. The engine decides admission (declared, within bounds,
/// before the plugin's deadline, fewer than `max_in_flight`) and refuses with a
/// stable code; `authorize` and `handle` are the host's policy. Zero bounds use
/// the defaults (30 s, 1 MiB, 4).
#[cfg(not(feature = "guest-only"))]
pub struct Services {
    pub authorize: ReverseAuthorize,
    pub handle: ReverseHandle,
    pub timeout: Duration,
    pub max_payload_bytes: u32,
    pub max_in_flight: u32,
}
/// The policy and bounds of a registry source: its reverse calls are authorized
/// by `authorize` and served by the registry. Zero bounds use the defaults
/// (30 s, 1 MiB, 4).
#[cfg(not(feature = "guest-only"))]
pub struct RegistrySource {
    pub authorize: ReverseAuthorize,
    pub timeout: Duration,
    pub max_payload_bytes: u32,
    pub max_in_flight: u32,
}
#[cfg(not(feature = "guest-only"))]
#[derive(Default)]
pub struct Process<'a> {
    pub executable: &'a str,
    pub arguments: &'a [&'a str],
    pub environment: &'a [&'a str],
}

/// The host's policies, served from its events.
#[cfg(not(feature = "guest-only"))]
struct HostHooks {
    verify: Policy,
    authorize: Policy,
    observe: Option<Observer>,
    reverse_authorize: Option<ReverseAuthorize>,
    /// None for a registry source, whose calls the registry serves.
    reverse: Option<ReverseHandle>,
    /// The longest a reverse call may take.
    reverse_timeout: Duration,
}
#[cfg(not(feature = "guest-only"))]
struct HostEvents(Arc<HostHooks>);
/// The longest the engine waits for the answer to a policy question.
#[cfg(not(feature = "guest-only"))]
const EVENT_TIMEOUT: Duration = Duration::from_secs(30);
/// What the plugin is told when a reverse hook fails: the engine's own failure, so nothing private leaks.
#[cfg(not(feature = "guest-only"))]
const SERVICE_FAILED: &str = r#"{"code":"operation_failed","message":"host service failed"}"#;
#[cfg(not(feature = "guest-only"))]
impl object::Events for HostEvents {
    fn event(&self, driver: &Arc<object::Driver>, event: object::Event<'_>) {
        if event.kind == "observe" {
            if let Some(f) = &self.0.observe {
                let _ = catch_unwind(AssertUnwindSafe(|| f(event.data)));
            }
            return;
        }
        let kind = match event.kind {
            "verify" | "authorize" | "reverse_authorize" | "reverse" if event.ticket != 0 => {
                event.kind.to_owned()
            }
            _ => return,
        };
        // A question is answered on a thread of its own, so a slow policy or reverse hook
        // holds up neither the host's other calls nor their results.
        let limit = if kind.starts_with("reverse") {
            self.0.reverse_timeout
        } else {
            EVENT_TIMEOUT
        };
        let remaining = driver.remaining(event.tag, limit);
        let (hooks, driver2, ticket, data) = (
            self.0.clone(),
            driver.clone(),
            event.ticket,
            event.data.to_vec(),
        );
        let answer = move || {
            let reply = hooks.answer(&kind, &driver2, ticket, &data, remaining);
            if !driver2.is_closing() && driver2.answer(&reply).is_err_and(|e| e == Error::INVALID) {
                // A payload or error that is not JSON: the engine's own failure instead.
                let _ = driver2.answer(&format!(
                    r#"{{"ticket":{ticket},"error":{SERVICE_FAILED}}}"#
                ));
            }
        };
        if let Err(e) = thread::Builder::new()
            .name("ext-pledge-answer".into())
            .spawn(answer)
        {
            drop(e);
            let _ = driver.answer(&format!(r#"{{"ticket":{},"allow":false}}"#, event.ticket));
        }
    }
}
#[cfg(not(feature = "guest-only"))]
impl HostHooks {
    /// The answer to one question: a policy allows when it returns Ok, and a reverse hook's
    /// failure or panic is a private failure.
    fn answer(
        &self,
        kind: &str,
        driver: &object::Driver,
        ticket: u64,
        data: &[u8],
        remaining: Duration,
    ) -> String {
        let call = || ReverseCall {
            request: data,
            remaining,
            deadline: std::time::Instant::now() + remaining,
            driver,
        };
        let allow = |ok: bool| format!(r#"{{"ticket":{ticket},"allow":{ok}}}"#);
        match kind {
            "verify" => allow(
                catch_unwind(AssertUnwindSafe(|| (self.verify)(data).is_ok())).unwrap_or(false),
            ),
            "authorize" => allow(
                catch_unwind(AssertUnwindSafe(|| (self.authorize)(data).is_ok())).unwrap_or(false),
            ),
            "reverse_authorize" => allow(self.reverse_authorize.as_ref().is_some_and(|f| {
                catch_unwind(AssertUnwindSafe(|| f(call()).is_ok())).unwrap_or(false)
            })),
            _ => {
                let reply = self
                    .reverse
                    .as_ref()
                    .and_then(|f| catch_unwind(AssertUnwindSafe(|| f(call()))).ok());
                match reply {
                    Some(Ok(ReverseReply::Payload(v))) if v.is_empty() => {
                        format!(r#"{{"ticket":{ticket},"payload":null}}"#)
                    }
                    Some(Ok(ReverseReply::Payload(v))) => {
                        format!(
                            r#"{{"ticket":{ticket},"payload":{}}}"#,
                            String::from_utf8_lossy(&v)
                        )
                    }
                    Some(Ok(ReverseReply::PublicError(v))) => {
                        format!(
                            r#"{{"ticket":{ticket},"error":{}}}"#,
                            String::from_utf8_lossy(&v)
                        )
                    }
                    _ => format!(r#"{{"ticket":{ticket},"error":{SERVICE_FAILED}}}"#),
                }
            }
        }
    }
}

#[cfg(not(feature = "guest-only"))]
enum Live {
    /// Not opened yet: the builders may still change what it is opened with.
    Unopened(Option<HostHooks>),
    Open(Arc<object::Driver>),
    Failed(Error),
    Closed,
}

/// A host session over the engine's described interface: the host object runs each
/// operation on the engine's pool, and one dispatcher thread per host takes their results
/// and serves its policy questions, progress and reverse calls (each question on a thread
/// of its own). The host is opened by its first operation, so the builders come first.
/// Policy callbacks must not reenter this same host.
#[cfg(not(feature = "guest-only"))]
pub struct Host {
    executable: String,
    arguments: Vec<String>,
    environment: Vec<String>,
    descriptor: Vec<u8>,
    services: Option<(u32, u32, u32)>,
    observe: bool,
    live: Mutex<Live>,
    /// The registry this host is a source of, kept alive while the host is.
    source_of: Option<Arc<RegistryInner>>,
    /// The contracts this host serves in registries; unregistered before the host
    /// is closed, so no registry holds it afterwards.
    registered: Mutex<Vec<(Arc<RegistryInner>, String, String)>>,
}
#[cfg(not(feature = "guest-only"))]
fn no_nul(s: &str) -> Result<String, Error> {
    if s.contains('\0') {
        Err(Error::INVALID)
    } else {
        Ok(s.to_owned())
    }
}
#[cfg(not(feature = "guest-only"))]
fn bound(d: Duration) -> Result<u32, Error> {
    if d.is_zero() {
        Ok(0)
    } else {
        milliseconds(d)
    }
}
#[cfg(not(feature = "guest-only"))]
impl Host {
    /// A host of the plugin the process runs, under `descriptor`. `verify` admits the
    /// descriptor before the plugin starts and `authorize` each request before it is sent.
    pub fn process(
        process: Process<'_>,
        descriptor: &[u8],
        verify: Policy,
        authorize: Policy,
    ) -> Result<Self, Error> {
        service("descriptor.validate", descriptor)?;
        Ok(Self {
            executable: no_nul(process.executable)?,
            arguments: process
                .arguments
                .iter()
                .map(|s| no_nul(s))
                .collect::<Result<_, _>>()?,
            environment: process
                .environment
                .iter()
                .map(|s| no_nul(s))
                .collect::<Result<_, _>>()?,
            descriptor: descriptor.to_vec(),
            services: None,
            observe: false,
            live: Mutex::new(Live::Unopened(Some(HostHooks {
                verify,
                authorize,
                observe: None,
                reverse_authorize: None,
                reverse: None,
                reverse_timeout: EVENT_TIMEOUT,
            }))),
            source_of: None,
            registered: Mutex::new(Vec::new()),
        })
    }
    fn hooks(&mut self) -> Result<&mut HostHooks, Error> {
        match self.live.get_mut().unwrap_or_else(|e| e.into_inner()) {
            Live::Unopened(Some(hooks)) => Ok(hooks),
            _ => Err(Error::SEQUENCE),
        }
    }
    /// Offer reverse-call services to the plugin. Install before start. The hooks run on
    /// threads of their own, several at a time, and must not reenter this host.
    pub fn with_services(mut self, services: Services) -> Result<Self, Error> {
        let timeout = bound(services.timeout)?;
        let hooks = self.hooks()?;
        hooks.reverse_authorize = Some(services.authorize);
        hooks.reverse = Some(services.handle);
        if timeout != 0 {
            hooks.reverse_timeout = services.timeout;
        }
        self.services = Some((timeout, services.max_payload_bytes, services.max_in_flight));
        Ok(self)
    }
    /// Make this host a source of `registry`: its plugin's reverse calls are
    /// served by forward calls to the hosts registered there, along the declared
    /// edges. `authorize` runs first, as for every reverse call. Install before
    /// start, in place of `with_services`.
    pub fn with_registry(
        mut self,
        registry: &Registry,
        source: RegistrySource,
    ) -> Result<Self, Error> {
        let timeout = bound(source.timeout)?;
        let hooks = self.hooks()?;
        hooks.reverse_authorize = Some(source.authorize);
        hooks.reverse = None;
        if timeout != 0 {
            hooks.reverse_timeout = source.timeout;
        }
        self.services = Some((timeout, source.max_payload_bytes, source.max_in_flight));
        self.source_of = Some(registry.inner.clone());
        Ok(self)
    }
    /// Install before start. Receives metadata-only JSON on the host's dispatcher
    /// thread; must be fast, nonblocking, and must not reenter this host. Panics are contained.
    pub fn with_observer(mut self, observer: Observer) -> Result<Self, Error> {
        self.hooks()?.observe = Some(observer);
        self.observe = true;
        Ok(self)
    }
    fn config(&self) -> String {
        let args: Vec<&str> = self.arguments.iter().map(String::as_str).collect();
        let env: Vec<&str> = self.environment.iter().map(String::as_str).collect();
        let mut config = format!(
            r#"{{"object":"host","descriptor":{},"backend":{{"kind":"process","executable":{},"arguments":{},"environment":{}}},"verify":"event","authorize":"event","observe":{}"#,
            String::from_utf8_lossy(&self.descriptor),
            json::string(&self.executable),
            json::strings(&args),
            json::strings(&env),
            self.observe
        );
        if let Some((timeout, payload, in_flight)) = self.services {
            config += &format!(
                r#","services":{{"timeout_ms":{timeout},"max_payload_bytes":{payload},"max_in_flight":{in_flight}}}"#
            );
        }
        if let Some(registry) = &self.source_of {
            config += &format!(r#","registry":{}"#, registry.object.handle());
        }
        config + "}"
    }
    /// The open host, opened by the first operation that needs it.
    fn driver(&self) -> Result<Arc<object::Driver>, Error> {
        let mut live = self.live.lock().unwrap_or_else(|e| e.into_inner());
        match &mut *live {
            Live::Open(driver) => Ok(driver.clone()),
            Live::Failed(e) => Err(*e),
            Live::Closed => Err(Error::CLOSED),
            Live::Unopened(hooks) => {
                let hooks = hooks.take().ok_or(Error::CLOSED)?;
                match object::Driver::open(
                    self.config().as_bytes(),
                    Arc::new(HostEvents(Arc::new(hooks))),
                ) {
                    Ok(driver) => {
                        *live = Live::Open(driver.clone());
                        Ok(driver)
                    }
                    Err(e) => {
                        *live = Live::Failed(e);
                        Err(e)
                    }
                }
            }
        }
    }
    fn run(
        &self,
        operation: &str,
        fields: &str,
        options: CallOptions<'_>,
        progress: Option<&EventHook<'_>>,
    ) -> Result<Vec<u8>, Error> {
        self.driver()?
            .run(operation, fields, options.timeout, options.cancel, progress)
    }
    pub fn start(&self, options: CallOptions<'_>) -> Result<(), Error> {
        self.run("start", "", options, None).map(drop)
    }
    pub fn invoke(&self, request: &[u8], options: CallOptions<'_>) -> Result<Vec<u8>, Error> {
        let request = std::str::from_utf8(request).map_err(|_| Error::INVALID)?;
        self.run("invoke", &format!(r#","request":{request}"#), options, None)
    }
    /// Generate envelope identity, surface, ID and deadline from
    /// {"contract":{"name":...,"version":...},"operation":...,"payload":...}.
    pub fn call(&self, input: &[u8], options: CallOptions<'_>) -> Result<Vec<u8>, Error> {
        let input = std::str::from_utf8(input).map_err(|_| Error::INVALID)?;
        self.run("call", &format!(r#","call":{input}"#), options, None)
    }
    /// [`Host::call`] for an operation that declares progress: `progress.on_event`
    /// receives the JSON of each event while the call runs. The engine validates
    /// the events, applies the rate limit and delivers what passes before this
    /// returns, ending with a marker for any it dropped.
    pub fn call_progress(
        &self,
        input: &[u8],
        options: CallOptions<'_>,
        progress: &Progress<'_>,
    ) -> Result<Vec<u8>, Error> {
        let input = std::str::from_utf8(input).map_err(|_| Error::INVALID)?;
        let fields = format!(
            r#","call":{input},"progress":{{"events_per_second":{},"bytes_per_second":{}}}"#,
            progress.events_per_second, progress.bytes_per_second
        );
        self.run("call", &fields, options, progress.on_event)
    }
    pub fn drain(&self, options: CallOptions<'_>) -> Result<(), Error> {
        self.run("drain", "", options, None).map(drop)
    }
    /// Aborts the session: calls in flight end, and the host serves no more.
    pub fn close(&self) {
        let live = std::mem::replace(
            &mut *self.live.lock().unwrap_or_else(|e| e.into_inner()),
            Live::Closed,
        );
        if let Live::Open(driver) = live {
            driver.close();
        }
    }
    /// 0 created, 1 ready, 2 draining, 3 closed, 4 failed (`ext_pledge_host_state`).
    pub fn state(&self) -> i32 {
        let driver = match &*self.live.lock().unwrap_or_else(|e| e.into_inner()) {
            Live::Unopened(_) => return 0,
            Live::Failed(_) => return 4,
            Live::Closed => return 3,
            Live::Open(driver) => driver.clone(),
        };
        match driver.object.call("state", b"{}").as_deref() {
            Ok(b"\"created\"") => 0,
            Ok(b"\"ready\"") => 1,
            Ok(b"\"draining\"") => 2,
            Ok(b"\"failed\"") => 4,
            _ => 3,
        }
    }
}
#[cfg(not(feature = "guest-only"))]
impl Drop for Host {
    fn drop(&mut self) {
        let registered =
            std::mem::take(&mut *self.registered.lock().unwrap_or_else(|e| e.into_inner()));
        for (registry, name, version) in &registered {
            let _ = registry.unregister(name, version);
        }
        self.close();
    }
}

/// One end of a registry edge: a contract and an operation in it.
#[cfg(not(feature = "guest-only"))]
#[derive(Clone, Copy, Debug)]
pub struct Endpoint<'a> {
    pub name: &'a str,
    pub version: &'a str,
    pub operation: &'a str,
}

#[cfg(not(feature = "guest-only"))]
struct RegistryInner {
    object: object::Object,
}
#[cfg(not(feature = "guest-only"))]
impl RegistryInner {
    fn unregister(&self, name: &str, version: &str) -> Result<(), Error> {
        let input = format!(
            r#"{{"name":{},"version":{}}}"#,
            json::string(name),
            json::string(version)
        );
        self.object.call("unregister", input.as_bytes()).map(drop)
    }
}

/// A guest registry (the registry object of the described interface): a reverse call one
/// guest makes is served by a forward call to another guest, along an edge the
/// host declared. Undeclared edges are refused with `reverse_undeclared`,
/// unregistered targets with `reverse_unavailable`, and a call that would
/// re-enter a host already on its call chain with `denied`; the target's answer
/// passes through unchanged. A host is a source once `Host::with_registry`
/// attaches it, and a target once `register` names a contract it serves; it is
/// unregistered when it is dropped. Safe to share between threads.
#[cfg(not(feature = "guest-only"))]
pub struct Registry {
    inner: Arc<RegistryInner>,
}
#[cfg(not(feature = "guest-only"))]
impl Registry {
    pub fn new() -> Result<Self, Error> {
        Ok(Self {
            inner: Arc::new(RegistryInner {
                object: object::Object::open(br#"{"object":"registry"}"#)?,
            }),
        })
    }
    /// Names `host`, which must be started and list the contract, as the host that
    /// serves `name`/`version`. `Error::UNSUPPORTED` when its descriptor does not
    /// list it, `Error::EXISTS` when the contract is already registered.
    pub fn register(&self, name: &str, version: &str, host: &Host) -> Result<(), Error> {
        let target = host.driver()?.object.handle();
        let mut registered = host.registered.lock().unwrap_or_else(|e| e.into_inner());
        let input = format!(
            r#"{{"name":{},"version":{},"target":{target}}}"#,
            json::string(name),
            json::string(version)
        );
        self.inner.object.call("register", input.as_bytes())?;
        registered.push((self.inner.clone(), name.to_owned(), version.to_owned()));
        Ok(())
    }
    /// Removes the contract and waits for the forward calls routed to its host.
    /// `Error::NOT_FOUND` when it is not registered.
    pub fn unregister(&self, name: &str, version: &str) -> Result<(), Error> {
        self.inner.unregister(name, version)
    }
    /// Declares one edge: a reverse call of `from` is served by a call of `to`.
    /// `Error::EXISTS` when that reverse operation is already routed.
    pub fn route(&self, from: Endpoint<'_>, to: Endpoint<'_>) -> Result<(), Error> {
        let input = format!(
            r#"{{"name":{},"version":{},"operation":{},"target_name":{},"target_version":{},"target_operation":{}}}"#,
            json::string(from.name),
            json::string(from.version),
            json::string(from.operation),
            json::string(to.name),
            json::string(to.version),
            json::string(to.operation)
        );
        self.inner.object.call("route", input.as_bytes()).map(drop)
    }
}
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
/// Run a pure bounded JSON engine service; see lib/pledge/services.md.
pub fn service(operation: &str, input: &[u8]) -> Result<Vec<u8>, Error> {
    let name = cstring(operation)?;
    output(|out| unsafe {
        ffi::ext_pledge_services_call(name.as_ptr(), input.as_ptr(), input.len(), out)
    })
}
pub fn sha256(input: &[u8]) -> [u8; 32] {
    let mut out = [0; 32];
    unsafe {
        ffi::ext_pledge_sha256(input.as_ptr(), input.len(), out.as_mut_ptr());
    }
    out
}
#[cfg(not(feature = "guest-only"))]
pub fn verify_artifacts(manifest: &[u8], root: &str) -> Result<(), Error> {
    let root = cstring(root)?;
    check(unsafe {
        ffi::ext_pledge_package_verify(manifest.as_ptr(), manifest.len(), root.as_ptr())
    })
}
#[cfg(not(feature = "guest-only"))]
pub fn directory_digest(root: &str) -> Result<[u8; 32], Error> {
    let root = cstring(root)?;
    let mut out = [0; 32];
    check(unsafe { ffi::ext_pledge_directory_digest(root.as_ptr(), out.as_mut_ptr()) })?;
    Ok(out)
}
#[cfg(test)]
mod tests {
    use super::*;
    const DESCRIPTOR: &[u8] = include_bytes!("../../../../lib/pledge/testdata/v1/descriptor.json");
    #[test]
    fn services() {
        assert!(service("descriptor.validate", DESCRIPTOR).is_ok());
        assert_eq!(
            sha256(b"abc"),
            [
                0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae,
                0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61,
                0xf2, 0x00, 0x15, 0xad
            ]
        );
        assert_eq!(service("unknown", b"{}"), Err(Error(4)));
    }
    #[test]
    fn cancellation() {
        let c = Cancellation::new().unwrap();
        assert!(!c.is_canceled());
        c.cancel();
        assert!(c.is_canceled());
    }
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
