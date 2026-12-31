//! Event streams (`ext.stream/v2`, docs/adr-event-streams.md): streams of numbered items that are
//! kept until the host acknowledges them, so neither a slow host nor a lost answer loses one, and
//! that take input and a stop from the host.
//!
//! ```no_run
//! # use ext_io::addon::*;
//! # use std::{io::BufRead, sync::Arc};
//! # fn main() -> std::result::Result<(), Box<dyn std::error::Error>> {
//! # let mut registry = Registry::new(Identity { id: "a/b".into(), revision: "1".into(), version: String::new() })?;
//! let streams = EventStreams::new(EventStreamOptions::default(), |parameters| {
//!     let path = parameters["path"].as_str().ok_or(Error::Invalid)?.to_owned();
//!     Ok(move |stream: EventStream| {
//!         // On a thread of its own.
//!         for line in std::io::BufReader::new(std::fs::File::open(path)?).lines() {
//!             stream.write(line?)?;
//!         }
//!         Ok(())
//!     })
//! })?;
//! streams.register(&mut registry)?;
//! serve_stdio(&registry.guest(Arc::new(|_| Ok(())))?)?;
//! # Ok(())
//! # }
//! ```
//!
//! The descriptor then lists the contract's five operations (open, read, send, stop, close) and,
//! under `reverse`, `ready` of `ext.stream.signal/v2`: the guest tells the host at once when a
//! stream has something, and the host need not wait inside it. The C ABI carries no signals, and
//! the host waits in the guest instead. The work needs threads, so `Mode::Inline` and WASI have no
//! event streams: `open` answers `unsupported` there.
use crate::addon::{
    wire, CallContext, ContractRef, Error, Method, Operation, Registry, RemoteError, Request,
    Result, Reverse,
};
use serde::Serialize;
use serde_json::{json, Map, Value};
use std::{
    any::Any,
    collections::{HashMap, VecDeque},
    hash::{BuildHasher, RandomState},
    panic::{catch_unwind, AssertUnwindSafe},
    sync::{Arc, Condvar, Mutex, MutexGuard},
    thread,
    time::{Duration, Instant},
};

/// The most items one read answers.
pub const MAX_ITEMS: usize = 256;
/// The most bytes of JSON one read answers, and one value may be.
pub const MAX_BATCH_BYTES: usize = 1 << 20;
/// The longest one read waits in the guest.
pub const MAX_WAIT: Duration = Duration::from_millis(1000);

/// Why a stream's write or input did not happen. The work may return `Closed` and `Stopped` with
/// `?`: the stream then ends `stopped`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum StreamError {
    /// The host closed the stream, or its work has ended: return from the work.
    Closed,
    /// The host asked the work to stop, and no input is left.
    Stopped,
    /// The time is up and the host has not acknowledged the stream's items. Nothing was added.
    Full,
    /// The time is up and no input came.
    Empty,
    /// Not a value the wire can carry: more than 1 MiB of JSON, more than 60 levels, or not JSON.
    Invalid,
}
impl std::fmt::Display for StreamError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(match self {
            Self::Closed => "the stream is closed",
            Self::Stopped => "the host stopped the stream",
            Self::Full => "the host has not acknowledged the stream's items",
            Self::Empty => "no input",
            Self::Invalid => "not a value the wire can carry",
        })
    }
}
impl std::error::Error for StreamError {}

/// How a stream's work ends: `Ok` is `done`, or `stopped` if the host asked. [`Error::Remote`] is
/// `failed` with its code and message; any other error, or a panic, is reported only as `failed`,
/// since its text may be private.
pub type WorkResult = std::result::Result<(), Box<dyn std::error::Error + Send + Sync>>;

/// Names the subject a call acts for, from what the host vouches for.
pub type Scope = Arc<dyn Fn(&CallContext, &Request) -> Result<String> + Send + Sync>;

/// What a guest's event streams keep and who may use them.
#[derive(Clone)]
pub struct EventStreamOptions {
    /// The streams open at once, 1 to 1024. A finished one counts until the host closes it.
    pub capacity: usize,
    /// The items one stream keeps for the host; at the limit its work waits.
    pub max_items: usize,
    /// The inputs one stream keeps for its work; beyond them the host is told `busy`.
    pub max_inputs: usize,
    /// The bytes of the items, and of the inputs, that one stream keeps; at least 1 MiB.
    pub max_bytes: usize,
    /// What the streams outlive: `session`, `process` (the guest can be reached again) or
    /// `durable`.
    pub lifetime: String,
    /// Only the scope that opened a stream reaches it. Without one, every call is the one host's.
    pub scope: Option<Scope>,
}
impl Default for EventStreamOptions {
    fn default() -> Self {
        Self {
            capacity: 16,
            max_items: 1024,
            max_inputs: 64,
            max_bytes: 4 << 20,
            lifetime: "session".into(),
            scope: None,
        }
    }
}

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

/// Waits for a change until `deadline` (None: as long as it takes); None once the time is up.
fn wait<'a, T>(
    changed: &Condvar,
    guard: MutexGuard<'a, T>,
    deadline: Option<Instant>,
) -> Option<MutexGuard<'a, T>> {
    let Some(deadline) = deadline else {
        return Some(changed.wait(guard).unwrap_or_else(|e| e.into_inner()));
    };
    let left = deadline.checked_duration_since(Instant::now())?;
    if left.is_zero() {
        return None;
    }
    Some(
        changed
            .wait_timeout(guard, left)
            .unwrap_or_else(|e| e.into_inner())
            .0,
    )
}

/// The time a wait ends; None for one too far off to tell.
fn until(timeout: Duration) -> Option<Instant> {
    Instant::now().checked_add(timeout)
}

/// Values with their total size, first in first out.
#[derive(Default)]
struct Queue {
    values: VecDeque<(Value, usize)>,
    size: usize,
}
impl Queue {
    fn add(&mut self, value: Value, size: usize) {
        self.values.push_back((value, size));
        self.size += size;
    }
    fn take(&mut self) -> Option<Value> {
        let (value, size) = self.values.pop_front()?;
        self.size -= size;
        Some(value)
    }
    /// The first always fits, as one is bounded alone.
    fn fits(&self, size: usize, count: usize, most: usize) -> bool {
        self.values.is_empty() || (self.values.len() < count && self.size + size <= most)
    }
}

/// The value with its size as compact JSON. It is read inside the four levels of a read's answer
/// (payload, items, item, value), which count to the wire's 64.
fn encoded(value: Value) -> std::result::Result<(Value, usize), StreamError> {
    let mut framed = b"[[[[".to_vec();
    serde_json::to_writer(&mut framed, &value).map_err(|_| StreamError::Invalid)?;
    let size = framed.len() - 4;
    if size > MAX_BATCH_BYTES {
        return Err(StreamError::Invalid);
    }
    framed.extend_from_slice(b"]]]]");
    wire::decode(&framed).map_err(|_| StreamError::Invalid)?;
    Ok((value, size))
}

fn signal() -> ContractRef {
    ContractRef {
        name: "ext.stream.signal".into(),
        version: "v2".into(),
    }
}

/// How the work stands; `failed` carries its public error.
#[derive(Clone)]
enum State {
    Running,
    Done,
    Stopped,
    Failed(Value),
}

struct Inside {
    items: Queue, // what the host has not acknowledged
    inputs: Queue,
    last: u64,       // the number of the newest item
    last_input: u64, // the number of the newest input taken from the host
    state: State,
    stopping: bool,
    closed: bool,
    hungry: bool, // the host read to the end: the next change is worth a signal
    link: Option<Reverse>,
    on_stop: Vec<Box<dyn FnOnce() + Send>>,
}
impl Inside {
    fn running(&self) -> bool {
        matches!(self.state, State::Running)
    }
    /// The number of the newest item the host acknowledged.
    fn forgotten(&self) -> u64 {
        self.last - self.items.values.len() as u64
    }
}

struct Shared {
    id: String,
    scope: String,
    max_items: usize,
    max_bytes: usize,
    inside: Mutex<Inside>,
    changed: Condvar,
}
impl Shared {
    /// Wakes who waits, and tells the host if it waits for news. The signal is a hint: when it is
    /// lost, the host asks on its timer.
    fn news(&self, mut inside: MutexGuard<'_, Inside>) {
        self.changed.notify_all();
        let hungry = std::mem::take(&mut inside.hungry) && !inside.closed;
        let link = inside.link.clone().filter(|_| hungry);
        drop(inside);
        if let Some(link) = link {
            let _ = link.notify(&signal(), "ready", &json!({"id": self.id}));
        }
    }
    fn stop(&self, close: bool) {
        let mut inside = lock(&self.inside);
        inside.stopping = true;
        inside.closed |= close;
        let hooks = std::mem::take(&mut inside.on_stop);
        self.changed.notify_all();
        drop(inside);
        for hook in hooks {
            let _ = catch_unwind(AssertUnwindSafe(hook)); // the stop still counts
        }
    }
    fn finish(&self, result: thread::Result<WorkResult>) {
        let failed =
            |code: &str, message: &str| State::Failed(json!({"code": code, "message": message}));
        let private = || failed("failed", "the stream's work failed");
        let ended = |e: &StreamError| matches!(e, StreamError::Closed | StreamError::Stopped);
        let state = match result {
            Ok(Ok(())) => None,
            Ok(Err(e)) => Some(if e.downcast_ref::<StreamError>().is_some_and(ended) {
                State::Stopped
            } else if let Some(Error::Remote(e)) = e.downcast_ref::<Error>() {
                // An error the wire would refuse must not spoil the read that carries it.
                if wire::identifier(&e.code, false) && e.message.len() <= 4096 {
                    failed(&e.code, &e.message)
                } else {
                    private()
                }
            } else {
                private()
            }),
            Err(panic) => {
                forget(panic);
                Some(private())
            }
        };
        let mut inside = lock(&self.inside);
        inside.state = state.unwrap_or(if inside.stopping {
            State::Stopped
        } else {
            State::Done
        });
        let hooks = std::mem::take(&mut inside.on_stop);
        self.news(inside);
        drop(hooks);
    }
}

/// Drops what a panic carried; its own drop may panic too.
fn forget(panic: Box<dyn Any + Send>) {
    let _ = catch_unwind(AssertUnwindSafe(|| drop(panic)));
}

/// The work's side of one stream. Clones share it and may be used from any thread until the work
/// returns.
#[derive(Clone)]
pub struct EventStream(Arc<Shared>);
impl EventStream {
    /// What the host names the stream by.
    pub fn id(&self) -> &str {
        &self.0.id
    }
    /// Adds one item: any JSON value of at most 1 MiB and 60 levels. While the stream keeps as many
    /// items as it may, this waits for the host to acknowledge some, so the work slows to the host's
    /// pace. A stopped stream may still be written to; `Closed` says that nobody will read it.
    pub fn write(&self, value: impl Serialize) -> std::result::Result<(), StreamError> {
        self.write_by(value, None)
    }
    /// [`EventStream::write`], waiting at most `timeout`: `Full` after it.
    pub fn write_timeout(
        &self,
        value: impl Serialize,
        timeout: Duration,
    ) -> std::result::Result<(), StreamError> {
        self.write_by(value, until(timeout))
    }
    fn write_by(
        &self,
        value: impl Serialize,
        deadline: Option<Instant>,
    ) -> std::result::Result<(), StreamError> {
        let value = serde_json::to_value(value).map_err(|_| StreamError::Invalid)?;
        let (value, size) = encoded(value)?;
        let mut inside = lock(&self.0.inside);
        loop {
            if inside.closed || !inside.running() {
                return Err(StreamError::Closed);
            }
            if inside.items.fits(size, self.0.max_items, self.0.max_bytes) {
                break;
            }
            inside = wait(&self.0.changed, inside, deadline).ok_or(StreamError::Full)?;
        }
        inside.items.add(value, size);
        inside.last += 1;
        self.0.news(inside);
        Ok(())
    }
    /// Takes the next value the host sent, waiting for one. `Stopped` when none is left and the host
    /// asked the work to stop, `Closed` after a close.
    pub fn input(&self) -> std::result::Result<Value, StreamError> {
        self.input_by(None)
    }
    /// [`EventStream::input`], waiting at most `timeout`: `Empty` after it.
    pub fn input_timeout(&self, timeout: Duration) -> std::result::Result<Value, StreamError> {
        self.input_by(until(timeout))
    }
    fn input_by(&self, deadline: Option<Instant>) -> std::result::Result<Value, StreamError> {
        let mut inside = lock(&self.0.inside);
        loop {
            if inside.closed {
                return Err(StreamError::Closed);
            }
            if let Some(value) = inside.inputs.take() {
                return Ok(value);
            }
            if inside.stopping {
                return Err(StreamError::Stopped);
            }
            inside = wait(&self.0.changed, inside, deadline).ok_or(StreamError::Empty)?;
        }
    }
    /// Whether the host stopped or closed the stream.
    pub fn is_stopping(&self) -> bool {
        lock(&self.0.inside).stopping
    }
    /// Runs `hook` once the host stops or closes the stream, or now if it has, for work that waits in
    /// something else (a child process to kill, a socket to shut). It runs on the thread that serves
    /// the host, so it must return promptly; it is dropped unused when the work ends first.
    pub fn on_stop(&self, hook: impl FnOnce() + Send + 'static) {
        let mut inside = lock(&self.0.inside);
        if inside.stopping {
            drop(inside);
            hook();
        } else if inside.running() {
            inside.on_stop.push(Box::new(hook));
        }
    }
}

type Work = Box<dyn FnOnce(EventStream) -> WorkResult + Send>;

#[derive(Default)]
struct Table {
    streams: HashMap<String, Arc<Shared>>,
    opening: usize,
    closed: bool,
}

struct Set {
    open: Box<dyn Fn(Value) -> Result<Work> + Send + Sync>,
    options: EventStreamOptions,
    table: Mutex<Table>,                   // taken before a stream's own
    working: Arc<(Mutex<usize>, Condvar)>, // the threads whose work has not ended
    ids: RandomState,
}

/// A guest's event streams. Clones share them, and [`EventStreams::register`] keeps one in the
/// guest; when the last is dropped the streams close, as [`EventStreams::close`] says, waiting up to
/// five seconds.
#[derive(Clone)]
pub struct EventStreams(Arc<Set>);
impl EventStreams {
    /// `open` checks the parameters the host sent and returns the work, which runs on a thread of
    /// its own; an [`Error::Remote`] it returns reaches the host. `Error::Invalid` when a bound of
    /// `options` is out of range.
    pub fn new<W>(
        options: EventStreamOptions,
        open: impl Fn(Value) -> Result<W> + Send + Sync + 'static,
    ) -> Result<Self>
    where
        W: FnOnce(EventStream) -> WorkResult + Send + 'static,
    {
        if !(1..=1024).contains(&options.capacity)
            || options.max_items < 1
            || options.max_inputs < 1
            || options.max_bytes < MAX_BATCH_BYTES
            || !["session", "process", "durable"].contains(&options.lifetime.as_str())
        {
            return Err(Error::Invalid);
        }
        Ok(Self(Arc::new(Set {
            open: Box::new(move |parameters| Ok(Box::new(open(parameters)?) as Work)),
            options,
            table: Mutex::default(),
            working: Arc::default(),
            ids: RandomState::new(),
        })))
    }
    /// Adds the contract's operations to `registry`, and its signal to what the guest may call.
    pub fn register(&self, registry: &mut Registry) -> Result<()> {
        for operation in ["open", "read", "send", "stop", "close"] {
            let contract = ContractRef {
                name: "ext.stream".into(),
                version: "v2".into(),
            };
            let set = self.0.clone();
            registry.register(
                Method::<Value, Value>::new(contract, Operation::new(operation)),
                move |ctx, request, payload| set.handle(ctx, request, operation, payload),
            )?;
        }
        registry.declare_reverse(signal(), vec![Operation::new("ready")])
    }
    /// Closes every stream, refuses new ones and waits up to `timeout` for the work to end; whether
    /// it did. The threads of what is left go on.
    pub fn close(&self, timeout: Duration) -> bool {
        self.0.close(timeout)
    }
}

fn refuse<T>(code: &str, message: &str) -> Result<T> {
    Err(Error::Remote(RemoteError {
        code: code.into(),
        message: message.into(),
        retry_after_milliseconds: 0,
    }))
}
fn invalid<T>() -> Result<T> {
    refuse("invalid", "invalid stream request")
}
fn not_found<T>() -> Result<T> {
    refuse("not_found", "no such stream")
}
fn stale<T>() -> Result<T> {
    refuse("stale", "the position was acknowledged and forgotten")
}

/// The fields of one request, of which it may have no other.
struct Fields(Map<String, Value>);
impl Fields {
    fn of(payload: Value, allowed: &[&str]) -> Result<Self> {
        match payload {
            Value::Object(m) if m.keys().all(|k| allowed.contains(&k.as_str())) => Ok(Self(m)),
            _ => invalid(),
        }
    }
    fn number(&self, name: &str) -> Result<u64> {
        match self.0.get(name) {
            None => Ok(0),
            Some(v) => match v.as_u64() {
                Some(n) if n <= i64::MAX as u64 => Ok(n),
                _ => invalid(),
            },
        }
    }
    fn value(&mut self, name: &str) -> Result<Value> {
        self.0.remove(name).map_or_else(invalid, Ok)
    }
}

/// Counts a thread whose work has not ended.
struct Working(Arc<(Mutex<usize>, Condvar)>);
impl Working {
    fn new(count: &Arc<(Mutex<usize>, Condvar)>) -> Self {
        *lock(&count.0) += 1;
        Self(count.clone())
    }
}
impl Drop for Working {
    fn drop(&mut self) {
        *lock(&self.0 .0) -= 1;
        self.0 .1.notify_all();
    }
}

impl Set {
    fn handle(
        &self,
        ctx: &CallContext,
        request: &Request,
        operation: &str,
        payload: Value,
    ) -> Result<Value> {
        let scope = match &self.options.scope {
            None => "host".to_owned(),
            Some(scope) => scope(ctx, request)?,
        };
        if scope.is_empty() {
            return refuse("denied", "stream access denied");
        }
        let link = ctx.session_reverse().cloned();
        match operation {
            "open" => {
                if ctx.frames.is_some() && link.is_none() {
                    return refuse("unsupported", "streams need a connection read on a thread");
                }
                self.open(Fields::of(payload, &["parameters"])?, scope, link)
            }
            "read" => {
                let fields = Fields::of(payload, &["id", "after", "ack", "limit", "wait_ms"])?;
                self.read(fields, &scope, link)
            }
            "send" => {
                let fields = Fields::of(payload, &["id", "input", "value"])?;
                self.send(fields, &scope, link)
            }
            _ => {
                let close = operation == "close";
                let fields = Fields::of(payload, &["id"])?;
                if let Some(stream) = self.find(&fields, &scope, link, close)? {
                    stream.stop(close);
                }
                Ok(json!({}))
            }
        }
    }

    fn id(&self) -> String {
        // The hasher is keyed with the system's randomness, so nobody can tell an id from others.
        static NEXT: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
        let n = NEXT.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        (0..3)
            .map(|part| format!("{:016x}", self.ids.hash_one((n, part))))
            .collect()
    }

    fn open(&self, mut fields: Fields, scope: String, link: Option<Reverse>) -> Result<Value> {
        let parameters = fields.value("parameters")?;
        {
            let mut table = lock(&self.table);
            if table.closed {
                return refuse("closed", "the guest is closing");
            }
            if table.streams.len() + table.opening >= self.options.capacity {
                return refuse("busy", "too many streams are open");
            }
            table.opening += 1;
        }
        // Not under the lock: it is the guest's own code. A panic goes on once the place is free.
        let work = catch_unwind(AssertUnwindSafe(|| (self.open)(parameters)));
        let mut table = lock(&self.table);
        table.opening -= 1;
        let work = match work {
            Ok(work) => work?,
            Err(panic) => {
                drop(table);
                std::panic::resume_unwind(panic);
            }
        };
        if table.closed {
            return refuse("closed", "the guest is closing");
        }
        let stream = Arc::new(Shared {
            id: self.id(),
            scope,
            max_items: self.options.max_items,
            max_bytes: self.options.max_bytes,
            inside: Mutex::new(Inside {
                items: Queue::default(),
                inputs: Queue::default(),
                last: 0,
                last_input: 0,
                state: State::Running,
                stopping: false,
                closed: false,
                hungry: false,
                link,
                on_stop: Vec::new(),
            }),
            changed: Condvar::new(),
        });
        let (own, working) = (stream.clone(), Working::new(&self.working));
        let started = thread::Builder::new()
            .name("ext-stream".into())
            .spawn(move || {
                let handle = EventStream(own.clone());
                own.finish(catch_unwind(AssertUnwindSafe(|| work(handle))));
                drop(working);
            });
        if started.is_err() {
            return refuse("unsupported", "no thread for the stream's work");
        }
        let id = stream.id.clone();
        table.streams.insert(id.clone(), stream);
        Ok(json!({"id": id, "lifetime": self.options.lifetime}))
    }

    /// The stream a request names; None only when `forget` finds it gone already.
    fn find(
        &self,
        fields: &Fields,
        scope: &str,
        link: Option<Reverse>,
        forget: bool,
    ) -> Result<Option<Arc<Shared>>> {
        let id = match fields.0.get("id").and_then(Value::as_str) {
            Some(id) if (1..=64).contains(&id.len()) => id,
            _ => return invalid(),
        };
        let mut table = lock(&self.table);
        let Some(stream) = table.streams.get(id).cloned() else {
            return if forget { Ok(None) } else { not_found() };
        };
        if stream.scope != scope {
            return refuse("denied", "stream access denied");
        }
        if forget {
            table.streams.remove(id);
        }
        drop(table);
        if link.is_some() {
            lock(&stream.inside).link = link; // the session that asks is the one to signal
        }
        Ok(Some(stream))
    }

    fn read(&self, fields: Fields, scope: &str, link: Option<Reverse>) -> Result<Value> {
        let (after, ack) = (fields.number("after")?, fields.number("ack")?);
        let (limit, wait_ms) = (fields.number("limit")?, fields.number("wait_ms")?);
        if ack > after
            || !(1..=MAX_ITEMS as u64).contains(&limit)
            || wait_ms > MAX_WAIT.as_millis() as u64
        {
            return invalid();
        }
        let deadline = until(Duration::from_millis(wait_ms));
        let Some(stream) = self.find(&fields, scope, link, false)? else {
            return not_found();
        };
        let mut inside = lock(&stream.inside);
        if inside.closed {
            return not_found();
        }
        if after > inside.last {
            return invalid();
        }
        if after < inside.forgotten() {
            return stale();
        }
        if ack > inside.forgotten() {
            while ack > inside.forgotten() {
                inside.items.take();
            }
            stream.changed.notify_all(); // the work may be waiting for the room
        }
        while !inside.closed && inside.last <= after && inside.running() {
            // The state is looked at again once the time is up, so nothing is lost by a late wake.
            match wait(&stream.changed, inside, deadline) {
                Some(changed) => inside = changed,
                None => {
                    inside = lock(&stream.inside);
                    break;
                }
            }
        }
        if inside.closed {
            return not_found();
        }
        if after < inside.forgotten() {
            return stale();
        }
        let (mut items, mut size) = (Vec::new(), 0);
        let skip = (after - inside.forgotten()) as usize;
        for (value, bytes) in inside.items.values.iter().skip(skip).take(limit as usize) {
            if !items.is_empty() && size + bytes > MAX_BATCH_BYTES {
                break;
            }
            size += bytes;
            items.push(json!({"seq": after + items.len() as u64 + 1, "value": value}));
        }
        let mut state = "running";
        let mut error = None;
        if after + items.len() as u64 == inside.last {
            (state, error) = match &inside.state {
                State::Running => ("running", None),
                State::Done => ("done", None),
                State::Stopped => ("stopped", None),
                State::Failed(e) => ("failed", Some(e.clone())),
            };
            inside.hungry = inside.running();
        }
        let mut batch = json!({"items": items, "state": state});
        if let Some(error) = error {
            batch["error"] = error;
        }
        Ok(batch)
    }

    fn send(&self, mut fields: Fields, scope: &str, link: Option<Reverse>) -> Result<Value> {
        let number = fields.number("input")?;
        let value = fields.value("value")?;
        if number < 1 {
            return invalid();
        }
        let Ok((value, size)) = encoded(value) else {
            return invalid();
        };
        let Some(stream) = self.find(&fields, scope, link, false)? else {
            return not_found();
        };
        let mut inside = lock(&stream.inside);
        if inside.closed {
            return not_found();
        }
        if number <= inside.last_input {
            return Ok(json!({})); // taken already: its answer was lost
        }
        if number != inside.last_input + 1 {
            return invalid();
        }
        if !inside.running() {
            return refuse("stale", "the work has ended");
        }
        if !inside
            .inputs
            .fits(size, self.options.max_inputs, self.options.max_bytes)
        {
            return refuse("busy", "the stream's input is full");
        }
        inside.inputs.add(value, size);
        inside.last_input = number;
        stream.changed.notify_all();
        Ok(json!({}))
    }

    fn close(&self, timeout: Duration) -> bool {
        let deadline = until(timeout);
        let streams = {
            let mut table = lock(&self.table);
            table.closed = true;
            std::mem::take(&mut table.streams)
        };
        for stream in streams.values() {
            stream.stop(true);
        }
        let mut working = lock(&self.working.0);
        while *working > 0 {
            match wait(&self.working.1, working, deadline) {
                Some(changed) => working = changed,
                None => return *lock(&self.working.0) == 0,
            }
        }
        true
    }
}
impl Drop for Set {
    fn drop(&mut self) {
        self.close(Duration::from_secs(5));
    }
}

#[cfg(test)]
mod tests;
