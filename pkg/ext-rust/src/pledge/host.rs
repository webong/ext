//! A host of one addon over the engine's described interface.
use crate::pledge::{
    json, milliseconds, object, registry::RegistryInner, service, CallOptions, Error, Registry,
    RegistrySource,
};
use std::{
    panic::{catch_unwind, AssertUnwindSafe},
    sync::{Arc, Mutex},
    thread,
    time::Duration,
};
pub type Policy = Box<dyn Fn(&[u8]) -> Result<(), Error> + Send + Sync>;
pub type Observer = Box<dyn Fn(&[u8]) + Send + Sync>;
/// Receives the JSON of one progress event.
pub type EventHook<'a> = dyn Fn(&[u8]) + Sync + 'a;
/// Progress events of one call. A zero rate uses the default (50 events and 65536
/// bytes of text per second, with a burst of twice that); the rate travels to the
/// addon in the request, so both ends apply the same one.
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
pub struct ReverseCall<'a> {
    pub request: &'a [u8],
    /// The time left to this reverse call.
    pub remaining: Duration,
    deadline: std::time::Instant,
    driver: &'a object::Driver,
}
impl ReverseCall<'_> {
    /// Set when the time left runs out and when the host closes; the answer is then
    /// discarded. A hook polls it and stops early.
    pub fn is_canceled(&self) -> bool {
        self.driver.is_closing() || std::time::Instant::now() >= self.deadline
    }
}
/// A hook's answer to a reverse request: a payload (empty means null) or a public
/// error, the JSON of a RemoteError. Any other failure is private and reaches
/// the addon as `operation_failed`.
pub enum ReverseReply {
    Payload(Vec<u8>),
    PublicError(Vec<u8>),
}
pub type ReverseAuthorize = Box<dyn for<'a> Fn(ReverseCall<'a>) -> Result<(), Error> + Send + Sync>;
pub type ReverseHandle =
    Box<dyn for<'a> Fn(ReverseCall<'a>) -> Result<ReverseReply, Error> + Send + Sync>;
/// What a host offers its addon: the host operations the addon's descriptor
/// lists under `reverse`. The engine decides admission (declared, within bounds,
/// before the addon's deadline, fewer than `max_in_flight`) and refuses with a
/// stable code; `authorize` and `handle` are the host's policy. Zero bounds use
/// the defaults (30 s, 1 MiB, 4).
pub struct Services {
    pub authorize: ReverseAuthorize,
    pub handle: ReverseHandle,
    pub timeout: Duration,
    pub max_payload_bytes: u32,
    pub max_in_flight: u32,
}
#[derive(Default)]
pub struct Process<'a> {
    pub executable: &'a str,
    pub arguments: &'a [&'a str],
    pub environment: &'a [&'a str],
}

/// The host's policies, served from its events.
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
struct HostEvents(Arc<HostHooks>);
/// The longest the engine waits for the answer to a policy question.
const EVENT_TIMEOUT: Duration = Duration::from_secs(30);
/// What the addon is told when a reverse hook fails: the engine's own failure, so nothing private leaks.
const SERVICE_FAILED: &str = r#"{"code":"operation_failed","message":"host service failed"}"#;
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

enum Live {
    /// Not opened yet: the builders may still change what it is opened with.
    Unopened(Option<HostHooks>),
    Open(Arc<object::Driver>),
    Failed(Error),
    Closed,
}

/// A host of one addon over the engine's described interface: the host object runs each
/// operation on the engine's pool, and one dispatcher thread per host takes their results
/// and serves its policy questions, progress and reverse calls (each question on a thread
/// of its own). The host is opened by its first operation, so the builders come first.
/// Policy callbacks must not reenter this same host.
pub struct Host {
    /// The JSON of the backend the host is opened with.
    backend: String,
    descriptor: Vec<u8>,
    services: Option<(u32, u32, u32)>,
    observe: bool,
    live: Mutex<Live>,
    /// The registry this host is a source of, kept alive while the host is.
    source_of: Option<Arc<RegistryInner>>,
    /// The contracts this host serves in registries; unregistered before the host
    /// is closed, so no registry holds it afterwards.
    pub(crate) registered: Mutex<Vec<(Arc<RegistryInner>, String, String)>>,
}
fn no_nul(s: &str) -> Result<String, Error> {
    if s.contains('\0') {
        Err(Error::INVALID)
    } else {
        Ok(s.to_owned())
    }
}
fn bound(d: Duration) -> Result<u32, Error> {
    if d.is_zero() {
        Ok(0)
    } else {
        milliseconds(d)
    }
}
impl Host {
    /// A host of the addon the process runs, under `descriptor`. `verify` admits the
    /// descriptor before the addon starts and `authorize` each request before it is sent.
    pub fn process(
        process: Process<'_>,
        descriptor: &[u8],
        verify: Policy,
        authorize: Policy,
    ) -> Result<Self, Error> {
        let strings = |list: &[&str]| -> Result<String, Error> {
            let list = list
                .iter()
                .map(|s| no_nul(s))
                .collect::<Result<Vec<_>, _>>()?;
            Ok(json::strings(
                &list.iter().map(String::as_str).collect::<Vec<_>>(),
            ))
        };
        let backend = format!(
            r#"{{"kind":"process","executable":{},"arguments":{},"environment":{}}}"#,
            json::string(&no_nul(process.executable)?),
            strings(process.arguments)?,
            strings(process.environment)?
        );
        Self::new(backend, descriptor, verify, authorize)
    }
    /// A host of the addon a shared library exports through the guest C ABI
    /// (`ext_pledge_guest_*`), loaded into this process, under `descriptor`.
    pub fn shared_library(
        path: &str,
        descriptor: &[u8],
        verify: Policy,
        authorize: Policy,
    ) -> Result<Self, Error> {
        let backend = format!(
            r#"{{"kind":"shared_library","path":{}}}"#,
            json::string(&no_nul(path)?)
        );
        Self::new(backend, descriptor, verify, authorize)
    }
    fn new(
        backend: String,
        descriptor: &[u8],
        verify: Policy,
        authorize: Policy,
    ) -> Result<Self, Error> {
        service("descriptor.validate", descriptor)?;
        Ok(Self {
            backend,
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
    /// Offer reverse-call services to the addon. Install before start. The hooks run on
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
    /// Make this host a source of `registry`: its addon's reverse calls are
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
        let mut config = format!(
            r#"{{"object":"host","descriptor":{},"backend":{},"verify":"event","authorize":"event","observe":{}"#,
            String::from_utf8_lossy(&self.descriptor),
            self.backend,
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
    pub(crate) fn driver(&self) -> Result<Arc<object::Driver>, Error> {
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
