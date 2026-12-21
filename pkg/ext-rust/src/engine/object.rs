//! Objects of a library, driven by its description. An object whose description gives it the async
//! model (submit, results and cancel) has one thread of the binding's own, which waits on the
//! object's readiness descriptor, takes its results and serves its events: a call is submitted and
//! waited for, so it can be canceled, and closing the object ends the calls still waiting. Any
//! other object is called directly on the caller's thread. Events are served by [`Handlers`] by
//! kind, and answered as the description says: allowed or not, a payload or a public error, or not
//! at all.

use super::{json, Error, Library, ObjectDescription};
use std::{
    collections::HashMap,
    panic::{catch_unwind, AssertUnwindSafe},
    sync::{
        atomic::{AtomicBool, AtomicU64, Ordering},
        Arc, Condvar, Mutex, MutexGuard,
    },
    thread,
    time::{Duration, Instant},
};

/// The operations of the async model itself, called directly whatever the object.
const CONTROL: &[&str] = &[
    "submit",
    "results",
    "cancel",
    "events",
    "answer",
    "notify_fd",
    "sequence",
];

/// A request to stop one call, shared with the thread that asks. Cloning shares the request.
#[derive(Clone, Default, Debug)]
pub struct Cancel(Arc<AtomicBool>);

impl Cancel {
    pub fn new() -> Self {
        Self::default()
    }
    /// Asks the calls that carry it to stop; they end `Error::CANCELED`.
    pub fn cancel(&self) {
        self.0.store(true, Ordering::Release);
    }
    pub fn is_canceled(&self) -> bool {
        self.0.load(Ordering::Acquire)
    }
}

/// Why a handler did not answer with a payload. For an event answered "allow", any refusal
/// refuses. For one answered "result", `Public` is the JSON of the public error to answer
/// (`{"code":..., "message":...}`), and `Private` is a failure that stays private: the library's
/// default error is answered instead.
#[derive(Debug, Clone)]
pub enum Refusal {
    Private,
    Public(Vec<u8>),
}

/// One event, borrowed for the handler that serves it.
pub struct Event<'a> {
    /// Its kind in the description.
    pub kind: &'a str,
    /// The JSON of what it carries.
    pub data: &'a [u8],
    deadline: Option<Instant>,
    closing: &'a AtomicBool,
}

impl Event<'_> {
    /// The time the call it belongs to has left; None for an event of no call.
    pub fn remaining(&self) -> Option<Duration> {
        self.deadline
            .map(|d| d.saturating_duration_since(Instant::now()))
    }
    /// Set once its call's time is up or its object is closing: the answer is no longer wanted.
    /// A slow handler polls it and stops early.
    pub fn is_canceled(&self) -> bool {
        self.closing.load(Ordering::Acquire) || self.deadline.is_some_and(|d| Instant::now() >= d)
    }
}

/// Serves one kind of event: Ok is a payload (empty means null) or, for an event answered
/// "allow", an allowance. Runs on a thread of its own for an event that asks, and on the object's
/// thread, in order, for one that asks nothing; it must not reenter its object.
pub type Handler = Arc<dyn Fn(&Event<'_>) -> Result<Vec<u8>, Refusal> + Send + Sync>;

/// Handlers by event kind.
#[derive(Clone, Default)]
pub struct Handlers(HashMap<String, Handler>);

impl Handlers {
    pub fn new() -> Self {
        Self::default()
    }
    /// Serves events of `kind` with `handler`.
    pub fn on(
        mut self,
        kind: &str,
        handler: impl Fn(&Event<'_>) -> Result<Vec<u8>, Refusal> + Send + Sync + 'static,
    ) -> Self {
        self.0.insert(kind.to_owned(), Arc::new(handler));
        self
    }
    pub fn is_empty(&self) -> bool {
        self.0.is_empty()
    }
    fn kinds(&self) -> impl Iterator<Item = &str> {
        self.0.keys().map(String::as_str)
    }
    fn get(&self, kind: &str) -> Option<Handler> {
        self.0.get(kind).cloned()
    }
}

/// How one call runs.
#[derive(Clone, Default)]
pub struct Call {
    /// Its time limit, given to an operation whose input takes `timeout_ms`; the library's default
    /// otherwise.
    pub timeout: Option<Duration>,
    /// Asks it to stop. Only a submitted call (an object with the async model) can be stopped.
    pub cancel: Option<Cancel>,
    /// Handlers of the events the operation raises for this call (its `raises`), which reach them
    /// before the call returns.
    pub handlers: Handlers,
}

/// An object a library opened. Cloning shares it; the last clone dropped closes it.
#[derive(Clone)]
pub struct Object(Arc<Inner>);

struct Inner {
    library: Arc<Library>,
    kind: String,
    about: Arc<ObjectDescription>,
    handle: AtomicU64,
    driver: Option<Arc<Driver>>,
    /// Objects this one's config names, kept open while it is.
    kept: Mutex<Vec<Object>>,
}

impl std::fmt::Debug for Object {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Object")
            .field("library", &self.0.library.name())
            .field("kind", &self.0.kind)
            .field("handle", &self.handle())
            .finish()
    }
}

impl Object {
    pub(super) fn open(
        library: &Arc<Library>,
        kind: &str,
        config: &[u8],
        handlers: Handlers,
        managed: bool,
    ) -> Result<Self, Error> {
        let about = match library.description().objects.get(kind) {
            Some(about) if kind != "library" => Arc::new(about.clone()),
            _ => return Err(Error::UNSUPPORTED),
        };
        if handlers.kinds().any(|k| !about.events.contains_key(k)) {
            return Err(Error::UNSUPPORTED);
        }
        let config = with_fields(config, &format!(r#""object":{}"#, json::string(kind)))?;
        let handle = library.open_handle(config.as_bytes())?;
        let driver = if managed && (about.is_async() || !about.events.is_empty()) {
            match Driver::start(library.clone(), handle, about.clone(), handlers) {
                Ok(driver) => Some(driver),
                Err(e) => {
                    let _ = library.close_handle(handle);
                    return Err(e);
                }
            }
        } else {
            None
        };
        Ok(Self(Arc::new(Inner {
            library: library.clone(),
            kind: kind.to_owned(),
            about,
            handle: AtomicU64::new(handle),
            driver,
            kept: Mutex::new(Vec::new()),
        })))
    }

    /// Its kind in the description.
    pub fn kind(&self) -> &str {
        &self.0.kind
    }

    /// Its handle, as another object's config or input names it; 0 once closed.
    pub fn handle(&self) -> u64 {
        self.0.handle.load(Ordering::Acquire)
    }

    /// The library that opened it.
    pub fn library(&self) -> &Arc<Library> {
        &self.0.library
    }

    /// Its kind's description.
    pub fn description(&self) -> &ObjectDescription {
        &self.0.about
    }

    /// Keeps `other` open while this object is, for an object whose config or input named it (a
    /// watch its store, a host its registry): the library refuses to close an object another
    /// depends on.
    pub fn keep(&self, other: &Object) {
        self.0
            .kept
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .push(other.clone());
    }

    /// Runs `operation` with `input` (a JSON object) and returns the JSON it answers.
    pub fn call(&self, operation: &str, input: &[u8]) -> Result<Vec<u8>, Error> {
        self.call_with(operation, input, &Call::default())
    }

    /// [`Object::call`] with a time limit, a cancellation and handlers for the call's own events.
    pub fn call_with(&self, operation: &str, input: &[u8], call: &Call) -> Result<Vec<u8>, Error> {
        let about = self
            .0
            .about
            .operations
            .get(operation)
            .ok_or(Error::UNSUPPORTED)?;
        if call
            .handlers
            .kinds()
            .any(|k| !about.raises.iter().any(|r| r == k))
        {
            return Err(Error::UNSUPPORTED);
        }
        let handle = self.handle();
        if handle == 0 {
            return Err(Error::CLOSED);
        }
        let submitted = self.0.about.is_async() && !CONTROL.contains(&operation);
        let driver = self.0.driver.as_ref().filter(|_| submitted);
        if driver.is_none() && !call.handlers.is_empty() {
            // The call's events reach its handlers only through the object's thread.
            return Err(Error::UNSUPPORTED);
        }
        let mut fields = String::new();
        if let Some(timeout) = call.timeout.filter(|_| about.takes("timeout_ms")) {
            let ms = timeout.as_millis().clamp(1, u32::MAX as u128);
            fields = format!(r#""timeout_ms":{ms}"#);
        }
        match driver {
            Some(driver) => {
                let tag = about.takes("tag").then(|| driver.tag());
                if let Some(tag) = &tag {
                    if !fields.is_empty() {
                        fields.push(',');
                    }
                    fields += &format!(r#""tag":"{tag}""#);
                }
                let input = with_fields(input, &fields)?;
                driver.run(operation, &input, tag, call)
            }
            None => {
                let input = with_fields(input, &fields)?;
                self.0.library.raw(handle, operation, input.as_bytes())
            }
        }
    }

    /// The object's readiness descriptor (a file descriptor on POSIX, an event HANDLE on Windows),
    /// for an object opened raw: readable while it has results or events to take, or is closing.
    /// Owned by the object: watch a copy of it, never read or close it.
    pub fn notify_fd(&self) -> Result<i64, Error> {
        let out = self.call("notify_fd", b"{}")?;
        std::str::from_utf8(&out)
            .ok()
            .and_then(|s| s.trim().parse().ok())
            .ok_or(Error::PROTOCOL)
    }

    /// Closes the object: its calls in flight end, the calls waiting on it return
    /// `Error::CLOSED`, and its thread is joined. Idempotent; dropping the last clone closes it.
    /// `Error::BUSY` when the library will not close it while another object depends on it (a
    /// store under its watch): an object with no thread of the binding's own stays open then.
    pub fn close(&self) -> Result<(), Error> {
        self.0.close()
    }
}

impl Inner {
    fn close(&self) -> Result<(), Error> {
        let handle = self.handle.swap(0, Ordering::AcqRel);
        if handle == 0 {
            return Ok(());
        }
        let Some(driver) = &self.driver else {
            let closed = self.library.close_handle(handle);
            if closed.is_err_and(|e| e == Error::BUSY) {
                self.handle.store(handle, Ordering::Release);
            }
            return closed;
        };
        // An object with a thread ends it whatever the library answers: its waiting calls end.
        driver.closing.store(true, Ordering::Release);
        let closed = self.library.close_handle(handle);
        driver.stop();
        closed
    }
}

impl Drop for Inner {
    fn drop(&mut self) {
        // Closed before the objects it keeps, which drop with it.
        let _ = self.close();
    }
}

/// `input` (a JSON object, or nothing for {}) with `fields` (members, without braces) first.
fn with_fields(input: &[u8], fields: &str) -> Result<String, Error> {
    let text = std::str::from_utf8(input)
        .map_err(|_| Error::INVALID)?
        .trim();
    let text = if text.is_empty() { "{}" } else { text };
    let inner = text
        .strip_prefix('{')
        .and_then(|t| t.strip_suffix('}'))
        .ok_or(Error::INVALID)?;
    if fields.is_empty() {
        return Ok(text.to_owned());
    }
    if inner.trim().is_empty() {
        Ok(format!("{{{fields}}}"))
    } else {
        Ok(format!("{{{fields},{inner}}}"))
    }
}

/// A call waiting for its result: its deadline and the handlers of its own events.
struct Waiting {
    deadline: Option<Instant>,
    handlers: Handlers,
}

#[derive(Default)]
struct Finished {
    results: HashMap<u64, Result<Vec<u8>, Error>>,
    ended: bool,
}

/// The thread of one object: takes its results and serves its events.
struct Driver {
    library: Arc<Library>,
    handle: u64,
    about: Arc<ObjectDescription>,
    handlers: Handlers,
    closing: AtomicBool,
    finished: Mutex<Finished>,
    changed: Condvar,
    calls: Mutex<HashMap<String, Waiting>>,
    next: AtomicU64,
    thread: Mutex<Option<thread::JoinHandle<()>>>,
}

impl Driver {
    fn start(
        library: Arc<Library>,
        handle: u64,
        about: Arc<ObjectDescription>,
        handlers: Handlers,
    ) -> Result<Arc<Self>, Error> {
        let watch = if about.serves("notify_fd") {
            let fd = library.raw(handle, "notify_fd", b"{}")?;
            let fd = std::str::from_utf8(&fd)
                .ok()
                .and_then(|s| s.trim().parse().ok())
                .ok_or(Error::PROTOCOL)?;
            Some(Watch::of(fd)?)
        } else {
            None
        };
        let driver = Arc::new(Self {
            library,
            handle,
            about,
            handlers,
            closing: AtomicBool::new(false),
            finished: Mutex::new(Finished::default()),
            changed: Condvar::new(),
            calls: Mutex::new(HashMap::new()),
            next: AtomicU64::new(0),
            thread: Mutex::new(None),
        });
        let serving = driver.clone();
        let thread = thread::Builder::new()
            .name("ext-engine-object".into())
            .spawn(move || serving.serve(watch))
            .map_err(|_| Error::own("out_of_memory"))?;
        *driver.thread.lock().unwrap_or_else(|e| e.into_inner()) = Some(thread);
        Ok(driver)
    }

    fn tag(&self) -> String {
        format!("c{}", self.next.fetch_add(1, Ordering::Relaxed) + 1)
    }

    fn lock_calls(&self) -> MutexGuard<'_, HashMap<String, Waiting>> {
        self.calls.lock().unwrap_or_else(|e| e.into_inner())
    }

    fn is_closing(&self) -> bool {
        self.closing.load(Ordering::Acquire)
    }

    /// Submits `operation` and waits for its result.
    fn run(
        &self,
        operation: &str,
        input: &str,
        tag: Option<String>,
        call: &Call,
    ) -> Result<Vec<u8>, Error> {
        if let Some(tag) = &tag {
            self.lock_calls().insert(
                tag.clone(),
                Waiting {
                    deadline: call.timeout.map(|t| Instant::now() + t),
                    handlers: call.handlers.clone(),
                },
            );
        }
        let result = self.submit_and_wait(operation, input, call.cancel.as_ref());
        if let Some(tag) = &tag {
            self.lock_calls().remove(tag);
        }
        result
    }

    fn submit_and_wait(
        &self,
        operation: &str,
        input: &str,
        cancel: Option<&Cancel>,
    ) -> Result<Vec<u8>, Error> {
        if self.is_closing() {
            return Err(Error::CLOSED);
        }
        let submit = format!(r#"{{"op":{},"input":{input}}}"#, json::string(operation));
        let id = json::uint(
            &self.library.raw(self.handle, "submit", submit.as_bytes())?,
            "id",
        )
        .ok_or(Error::PROTOCOL)?;
        let mut asked = false;
        let mut finished = self.finished.lock().unwrap_or_else(|e| e.into_inner());
        loop {
            if let Some(result) = finished.results.remove(&id) {
                return result;
            }
            if finished.ended {
                return Err(Error::CLOSED);
            }
            if !asked && cancel.is_some_and(Cancel::is_canceled) {
                asked = true;
                drop(finished);
                let _ = self.library.raw(
                    self.handle,
                    "cancel",
                    format!(r#"{{"id":{id}}}"#).as_bytes(),
                );
                finished = self.finished.lock().unwrap_or_else(|e| e.into_inner());
                continue;
            }
            // A cancellation is a flag to look at, so a call that has one looks often.
            let wait = if cancel.is_some() && !asked {
                Duration::from_millis(10)
            } else {
                Duration::from_secs(1)
            };
            finished = self
                .changed
                .wait_timeout(finished, wait)
                .unwrap_or_else(|e| e.into_inner())
                .0;
        }
    }

    /// Ends the thread (the object is already closed) and the calls still waiting.
    fn stop(&self) {
        let thread = self.thread.lock().unwrap_or_else(|e| e.into_inner()).take();
        if let Some(thread) = thread {
            if thread.thread().id() != thread::current().id() {
                let _ = thread.join();
            }
        }
        self.end();
    }

    fn end(&self) {
        self.finished
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .ended = true;
        self.changed.notify_all();
    }

    // Results first, then every event queued so far, then the results are handed over: a call's
    // events are queued before its result, so the events it raised reach it before it returns.
    fn serve(self: Arc<Self>, watch: Option<Watch>) {
        let results = self.about.serves("results");
        let events = self.about.serves("events");
        while !self.is_closing() {
            match &watch {
                Some(watch) => watch.wait(Duration::from_secs(1)),
                None => thread::sleep(Duration::from_millis(20)),
            }
            if self.is_closing() {
                break;
            }
            let mut done = Vec::new();
            let mut alive = !results
                || self.drain("results", |item| {
                    if let Some(id) = json::uint(item, "id") {
                        let status = json::uint(item, "status").unwrap_or(1) as i32;
                        let result = if status == 0 {
                            Ok(json::member(item, "result").unwrap_or(b"null").to_vec())
                        } else {
                            Err(self.library.error(status))
                        };
                        done.push((id, result));
                    }
                });
            alive &= !events || self.drain("events", |item| self.event(item));
            if !done.is_empty() {
                let mut finished = self.finished.lock().unwrap_or_else(|e| e.into_inner());
                finished.results.extend(done);
                drop(finished);
                self.changed.notify_all();
            }
            if !alive {
                break;
            }
        }
        self.end();
    }

    /// Takes everything `operation` has, in batches; false once the object is gone.
    fn drain(&self, operation: &str, mut each: impl FnMut(&[u8])) -> bool {
        loop {
            let Ok(batch) =
                self.library
                    .raw(self.handle, operation, br#"{"timeout_ms":0,"max":64}"#)
            else {
                return false;
            };
            let Some(items) = json::elements(&batch) else {
                return false;
            };
            for item in &items {
                each(item);
            }
            if items.len() < 64 {
                return true;
            }
        }
    }

    /// Serves one event: inline when it asks nothing, on a thread of its own when it asks.
    fn event(self: &Arc<Self>, item: &[u8]) {
        let ticket = json::uint(item, "ticket").unwrap_or(0);
        let kind = json::text(item, "kind").unwrap_or("");
        let tag = json::text(item, "tag");
        let data = json::member(item, "data").unwrap_or(b"null");
        let about = self.about.events.get(kind).cloned().unwrap_or_default();
        let (handler, deadline) = match tag.filter(|_| about.call) {
            Some(tag) => {
                let calls = self.lock_calls();
                let waiting = calls.get(tag);
                (
                    waiting
                        .and_then(|w| w.handlers.get(kind))
                        .or_else(|| self.handlers.get(kind)),
                    waiting.and_then(|w| w.deadline),
                )
            }
            None => (self.handlers.get(kind), None),
        };
        if ticket == 0 || about.answer == "none" {
            if let Some(handler) = handler {
                let event = Event {
                    kind,
                    data,
                    deadline,
                    closing: &self.closing,
                };
                let _ = catch_unwind(AssertUnwindSafe(|| handler(&event)));
            }
            return;
        }
        let (me, kind, data) = (self.clone(), kind.to_owned(), data.to_vec());
        let answer = move || {
            let event = Event {
                kind: &kind,
                data: &data,
                deadline,
                closing: &me.closing,
            };
            let reply = handler.and_then(|h| catch_unwind(AssertUnwindSafe(|| h(&event))).ok());
            let failure = || format!(r#"{{"ticket":{ticket},"error":{}}}"#, about.failure());
            let answer = match (about.answer.as_str(), reply) {
                ("result", Some(Ok(v))) if v.is_empty() => {
                    format!(r#"{{"ticket":{ticket},"payload":null}}"#)
                }
                ("result", Some(Ok(v))) => format!(
                    r#"{{"ticket":{ticket},"payload":{}}}"#,
                    String::from_utf8_lossy(&v)
                ),
                ("result", Some(Err(Refusal::Public(e)))) => format!(
                    r#"{{"ticket":{ticket},"error":{}}}"#,
                    String::from_utf8_lossy(&e)
                ),
                ("result", _) => failure(),
                (_, reply) => format!(
                    r#"{{"ticket":{ticket},"allow":{}}}"#,
                    matches!(reply, Some(Ok(_)))
                ),
            };
            if me.is_closing() {
                return;
            }
            let sent = me.library.raw(me.handle, "answer", answer.as_bytes());
            if about.answer == "result" && sent.is_err_and(|e| e == Error::INVALID) {
                // A payload or error that is not JSON: the library's own failure instead.
                let _ = me.library.raw(me.handle, "answer", failure().as_bytes());
            }
        };
        if thread::Builder::new()
            .name("ext-engine-answer".into())
            .spawn(answer)
            .is_err()
        {
            let refusal = format!(r#"{{"ticket":{ticket},"allow":false}}"#);
            let _ = self.library.raw(self.handle, "answer", refusal.as_bytes());
        }
    }
}

/// A copy of an object's readiness descriptor: it stays valid, and readable once the object
/// closes, after the object itself is freed.
struct Watch {
    #[cfg(unix)]
    fd: std::os::fd::OwnedFd,
    #[cfg(windows)]
    handle: std::os::windows::io::OwnedHandle,
}

impl Watch {
    fn of(raw: i64) -> Result<Self, Error> {
        #[cfg(unix)]
        {
            use std::os::fd::BorrowedFd;
            let fd = i32::try_from(raw).map_err(|_| Error::PROTOCOL)?;
            let fd = unsafe { BorrowedFd::borrow_raw(fd) }
                .try_clone_to_owned()
                .map_err(|_| Error::IO)?;
            Ok(Self { fd })
        }
        #[cfg(windows)]
        {
            use std::os::windows::io::BorrowedHandle;
            let handle =
                unsafe { BorrowedHandle::borrow_raw(raw as isize as *mut std::ffi::c_void) }
                    .try_clone_to_owned()
                    .map_err(|_| Error::IO)?;
            Ok(Self { handle })
        }
        #[cfg(not(any(unix, windows)))]
        {
            let _ = raw;
            Err(Error::UNSUPPORTED)
        }
    }

    /// Waits until the descriptor is readable, at most `timeout`.
    fn wait(&self, timeout: Duration) {
        let ms = timeout.as_millis().min(i32::MAX as u128) as i32;
        #[cfg(unix)]
        {
            use std::os::fd::AsRawFd;
            #[repr(C)]
            struct PollFd {
                fd: i32,
                events: i16,
                revents: i16,
            }
            #[cfg(target_os = "linux")]
            type Nfds = std::ffi::c_ulong;
            #[cfg(not(target_os = "linux"))]
            type Nfds = std::ffi::c_uint;
            extern "C" {
                fn poll(fds: *mut PollFd, n: Nfds, timeout: i32) -> i32;
            }
            let mut p = PollFd {
                fd: self.fd.as_raw_fd(),
                events: 1, // POLLIN
                revents: 0,
            };
            unsafe { poll(&mut p, 1, ms) };
        }
        #[cfg(windows)]
        {
            use std::os::windows::io::AsRawHandle;
            extern "system" {
                fn WaitForSingleObject(handle: *mut std::ffi::c_void, ms: u32) -> u32;
            }
            unsafe { WaitForSingleObject(self.handle.as_raw_handle(), ms as u32) };
        }
        #[cfg(not(any(unix, windows)))]
        thread::sleep(Duration::from_millis(ms as u64));
    }
}

#[cfg(test)]
mod tests {
    use super::with_fields;

    #[test]
    fn fields_go_first() {
        assert_eq!(with_fields(b"", "").unwrap(), "{}");
        assert_eq!(with_fields(b" {} ", r#""a":1"#).unwrap(), r#"{"a":1}"#);
        assert_eq!(
            with_fields(br#"{"b":2}"#, r#""a":1"#).unwrap(),
            r#"{"a":1,"b":2}"#
        );
        assert!(with_fields(b"[1]", r#""a":1"#).is_err());
        assert!(with_fields(b"\xff", "").is_err());
    }
}
