//! An object of the engine's described interface (`ext_pledge_open` in ext_pledge_host.h): a
//! handle, operations with JSON in and out, and one readiness descriptor. [`Object`] is the raw
//! form, for a caller that drives it from its own event loop (submit an operation, watch
//! [`Object::notify_fd`], take `results` and `events`). [`Host`](crate::pledge::Host) and
//! [`Registry`](crate::pledge::Registry) are built on it; a host's operations run on the engine's pool and
//! one dispatcher thread per host takes their results and serves its events.
use crate::pledge::{ffi, json, Error};
use std::{
    collections::HashMap,
    ffi::{c_char, CString},
    ptr, slice,
    sync::{
        atomic::{AtomicBool, AtomicU64, Ordering},
        Arc, Condvar, Mutex,
    },
    thread,
    time::{Duration, Instant},
};

/// One object of the described interface. Safe to share between threads; dropping it closes it.
#[derive(Debug)]
pub struct Object {
    handle: AtomicU64,
}

impl Object {
    /// Opens the object a JSON config names (`"object":"host"`, `"registry"`, `"store"`, ...).
    pub fn open(config: &[u8]) -> Result<Self, Error> {
        let mut handle = 0;
        crate::pledge::check(unsafe {
            ffi::ext_pledge_open(config.as_ptr().cast(), config.len(), &mut handle)
        })?;
        Ok(Self {
            handle: AtomicU64::new(handle),
        })
    }

    /// The engine's handle, for a config or input that names this object; 0 once closed.
    pub fn handle(&self) -> u64 {
        self.handle.load(Ordering::Acquire)
    }

    /// Runs one operation with a JSON object in and returns its JSON result. An operation that may
    /// wait (a host's start or call) blocks this thread; `submit` runs it on the engine's pool.
    pub fn call(&self, operation: &str, input: &[u8]) -> Result<Vec<u8>, Error> {
        let handle = self.handle();
        if handle == 0 {
            return Err(Error::CLOSED);
        }
        let op = CString::new(operation).map_err(|_| Error::INVALID)?;
        let mut out: *mut c_char = ptr::null_mut();
        let mut len = 0;
        let status = unsafe {
            ffi::ext_pledge_call(
                handle,
                op.as_ptr(),
                input.as_ptr().cast(),
                input.len(),
                &mut out,
                &mut len,
            )
        };
        let result = if status != 0 {
            Err(Error(status))
        } else if out.is_null() {
            Ok(b"null".to_vec())
        } else {
            Ok(unsafe { slice::from_raw_parts(out.cast::<u8>(), len) }.to_vec())
        };
        unsafe { ffi::ext_pledge_free(out.cast()) };
        result
    }

    /// The object's readiness descriptor (a file descriptor on POSIX, an event HANDLE on Windows):
    /// readable while it has events or results to take, or is closing. Owned by the object: watch a
    /// copy of it, never read or close it.
    pub fn notify_fd(&self) -> Result<i64, Error> {
        let out = self.call("notify_fd", b"{}")?;
        std::str::from_utf8(&out)
            .ok()
            .and_then(|s| s.parse().ok())
            .ok_or(Error::PROTOCOL)
    }

    /// Closes the object: its submitted operations are canceled and not waited for. Idempotent.
    pub fn close(&self) {
        let handle = self.handle.swap(0, Ordering::AcqRel);
        if handle != 0 {
            unsafe { ffi::ext_pledge_close(handle) };
        }
    }
}

impl Drop for Object {
    fn drop(&mut self) {
        self.close();
    }
}

/// Serves the events of one object: called on the dispatcher thread for each event, in order.
/// Its `answer` reaches the engine with [`Driver::answer`].
pub(crate) trait Events: Send + Sync + 'static {
    fn event(&self, driver: &Arc<Driver>, event: Event<'_>);
}

/// One event of the object's queue.
pub(crate) struct Event<'a> {
    pub ticket: u64,
    pub kind: &'a str,
    pub tag: Option<&'a str>,
    pub data: &'a [u8],
}

/// A borrowed progress hook, registered for the length of one call. It is only called with the
/// progress lock held, and removed under it before the call returns.
#[derive(Clone, Copy)]
struct Hook(*const (dyn Fn(&[u8]) + Sync + 'static));
unsafe impl Send for Hook {}

struct Call {
    deadline: Instant,
    progress: Option<Hook>,
}

#[derive(Default)]
struct Finished {
    results: HashMap<u64, Result<Vec<u8>, Error>>,
    ended: bool,
}

/// An object whose operations are submitted and whose results and events one thread takes.
pub(crate) struct Driver {
    pub object: Object,
    closing: AtomicBool,
    finished: Mutex<Finished>,
    changed: Condvar,
    calls: Mutex<HashMap<String, Call>>,
    next: AtomicU64,
    thread: Mutex<Option<thread::JoinHandle<()>>>,
}

impl Driver {
    /// Opens the object and starts the thread that serves it.
    pub fn open(config: &[u8], events: Arc<dyn Events>) -> Result<Arc<Self>, Error> {
        let object = Object::open(config)?;
        let watch = Watch::of(&object)?;
        let driver = Arc::new(Self {
            object,
            closing: AtomicBool::new(false),
            finished: Mutex::new(Finished::default()),
            changed: Condvar::new(),
            calls: Mutex::new(HashMap::new()),
            next: AtomicU64::new(0),
            thread: Mutex::new(None),
        });
        let serving = driver.clone();
        let thread = thread::Builder::new()
            .name("ext-pledge-object".into())
            .spawn(move || serving.serve(watch, events))
            .map_err(|_| Error(7))?;
        *driver.thread.lock().unwrap_or_else(|e| e.into_inner()) = Some(thread);
        Ok(driver)
    }

    /// Runs `operation` on the engine's pool and waits for its result. `fields` are the input's
    /// members other than timeout_ms and tag (empty, or starting with a comma). The call's events
    /// carry its tag: its progress reaches `progress` before this returns. A canceled call is
    /// asked to stop and still waited for.
    pub fn run(
        &self,
        operation: &str,
        fields: &str,
        timeout: Duration,
        cancel: Option<&crate::pledge::Cancellation>,
        progress: Option<&crate::pledge::EventHook<'_>>,
    ) -> Result<Vec<u8>, Error> {
        let ms = crate::pledge::milliseconds(timeout)?;
        let tag = format!("r{}", self.next.fetch_add(1, Ordering::Relaxed) + 1);
        // The hook outlives its use: it is removed below, under the lock the dispatcher calls it with.
        let progress = progress.map(|f| {
            Hook(unsafe {
                std::mem::transmute::<
                    *const (dyn Fn(&[u8]) + Sync + '_),
                    *const (dyn Fn(&[u8]) + Sync + 'static),
                >(f)
            })
        });
        self.lock_calls().insert(
            tag.clone(),
            Call {
                deadline: Instant::now() + timeout,
                progress,
            },
        );
        let result = self.submit_and_wait(operation, fields, ms, &tag, cancel);
        self.lock_calls().remove(&tag);
        result
    }

    fn submit_and_wait(
        &self,
        operation: &str,
        fields: &str,
        ms: u32,
        tag: &str,
        cancel: Option<&crate::pledge::Cancellation>,
    ) -> Result<Vec<u8>, Error> {
        if self.closing.load(Ordering::Acquire) {
            return Err(Error::CLOSED);
        }
        let input = format!(
            r#"{{"op":{},"input":{{"timeout_ms":{ms},"tag":"{tag}"{fields}}}}}"#,
            json::string(operation)
        );
        let id = json::uint(&self.object.call("submit", input.as_bytes())?, "id")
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
            if !asked && cancel.is_some_and(crate::pledge::Cancellation::is_canceled) {
                asked = true;
                drop(finished);
                let _ = self
                    .object
                    .call("cancel", format!(r#"{{"id":{id}}}"#).as_bytes());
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

    /// The time an answer to an event of the call `tag` has: what the call has left, at most `limit`.
    pub fn remaining(&self, tag: Option<&str>, limit: Duration) -> Duration {
        let left = tag
            .and_then(|t| self.lock_calls().get(t).map(|c| c.deadline))
            .map(|d| d.saturating_duration_since(Instant::now()));
        left.map_or(limit, |l| l.min(limit))
            .max(Duration::from_millis(1))
    }

    /// Whether the object is closing: an answer is no longer wanted.
    pub fn is_closing(&self) -> bool {
        self.closing.load(Ordering::Acquire)
    }

    /// Answers an event that asks; false when nothing is waiting for it any more.
    pub fn answer(&self, reply: &str) -> Result<(), Error> {
        self.object.call("answer", reply.as_bytes()).map(drop)
    }

    /// Closes the object and waits for its thread: calls still waiting end closed.
    pub fn close(&self) {
        self.closing.store(true, Ordering::Release);
        self.object.close();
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

    fn lock_calls(&self) -> std::sync::MutexGuard<'_, HashMap<String, Call>> {
        self.calls.lock().unwrap_or_else(|e| e.into_inner())
    }

    // Results first, then every event queued so far, then the results are handed over: a call's
    // events are queued before its result, so its progress is delivered before it returns.
    fn serve(self: Arc<Self>, watch: Watch, events: Arc<dyn Events>) {
        let me = self;
        while !me.is_closing() {
            watch.wait(Duration::from_secs(1));
            if me.is_closing() {
                break;
            }
            let mut done = Vec::new();
            let mut alive = me.drain("results", |item| {
                if let Some(id) = json::uint(item, "id") {
                    let status = json::uint(item, "status").unwrap_or(7) as i32;
                    let result = if status == 0 {
                        Ok(json::member(item, "result").unwrap_or(b"null").to_vec())
                    } else {
                        Err(Error(status))
                    };
                    done.push((id, result));
                }
            });
            alive &= me.drain("events", |item| {
                let event = Event {
                    ticket: json::uint(item, "ticket").unwrap_or(0),
                    kind: json::text(item, "kind").unwrap_or(""),
                    tag: json::text(item, "tag"),
                    data: json::member(item, "data").unwrap_or(b"null"),
                };
                if event.kind == "progress" {
                    let calls = me.lock_calls();
                    if let Some(Hook(f)) = event
                        .tag
                        .and_then(|t| calls.get(t))
                        .and_then(|c| c.progress)
                    {
                        let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| unsafe {
                            (*f)(event.data)
                        }));
                    }
                } else {
                    events.event(&me, event);
                }
            });
            if !done.is_empty() {
                let mut finished = me.finished.lock().unwrap_or_else(|e| e.into_inner());
                finished.results.extend(done);
                drop(finished);
                me.changed.notify_all();
            }
            if !alive {
                break;
            }
        }
        me.end();
    }

    /// Takes everything `operation` has, in batches; false once the object is gone.
    fn drain(&self, operation: &str, mut each: impl FnMut(&[u8])) -> bool {
        loop {
            let Ok(batch) = self.object.call(operation, br#"{"timeout_ms":0,"max":64}"#) else {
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
}

/// A copy of an object's readiness descriptor: it stays valid, and readable once the object closes,
/// after the object itself is freed.
struct Watch {
    #[cfg(unix)]
    fd: std::os::fd::OwnedFd,
    #[cfg(windows)]
    handle: std::os::windows::io::OwnedHandle,
}

impl Watch {
    fn of(object: &Object) -> Result<Self, Error> {
        let raw = object.notify_fd()?;
        #[cfg(unix)]
        {
            use std::os::fd::BorrowedFd;
            let fd = i32::try_from(raw).map_err(|_| Error::PROTOCOL)?;
            let fd = unsafe { BorrowedFd::borrow_raw(fd) }
                .try_clone_to_owned()
                .map_err(|_| Error(7))?;
            Ok(Self { fd })
        }
        #[cfg(windows)]
        {
            use std::os::windows::io::BorrowedHandle;
            let handle =
                unsafe { BorrowedHandle::borrow_raw(raw as isize as *mut std::ffi::c_void) }
                    .try_clone_to_owned()
                    .map_err(|_| Error(7))?;
            Ok(Self { handle })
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
    }
}
