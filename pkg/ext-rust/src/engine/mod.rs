//! The engine: ext's C libraries (`lib/pledge`, `lib/ledger`, `lib/agenda` and any that follows)
//! through the one interface they all have. Each library has six functions, `<prefix>_abi_version`,
//! `_open`, `_call`, `_close`, `_free` and `_code_name`, takes and answers JSON, and describes
//! itself (`describe` on handle 0, its `interface.json`). This module binds those and is driven by
//! the description, so it names no library: which one to use is the caller's choice, by name.
//!
//! - [`Library`] is one library, linked into the program (`EXT_ENGINE_LINK` at build time) or
//!   loaded from a path at run time. Its own operations are handle 0 ([`Library::call`]).
//! - [`Object`] is an object a library opened from a JSON config. It serves its events through
//!   [`Handlers`] and its operations block the caller; where the description gives the object the
//!   async model (submit, results, cancel) one thread per object takes its results and events, so a
//!   call can be canceled and a closed object ends the calls still waiting. [`Library::open_raw`]
//!   opens one without that thread, for a caller with an event loop of its own (`notify_fd`).
//!
//! Typed APIs for one library are generated from its description, not written here.

mod description;
mod error;
mod json;
mod load;
mod object;

pub use description::{Description, EventDescription, ObjectDescription, OperationDescription};
pub use error::Error;
pub use object::{Call, Cancel, Event, Handler, Handlers, Object, Refusal};

use std::{
    collections::HashMap,
    ffi::{c_char, c_void, CStr, CString},
    path::Path,
    ptr, slice,
    sync::{Arc, Mutex, OnceLock},
};

// The C signatures of the six functions, the same for every library.
pub(crate) type AbiVersionFn = unsafe extern "C" fn() -> u32;
pub(crate) type OpenFn = unsafe extern "C" fn(*const c_char, usize, *mut u64) -> i32;
pub(crate) type CallFn = unsafe extern "C" fn(
    u64,
    *const c_char,
    *const c_char,
    usize,
    *mut *mut c_char,
    *mut usize,
) -> i32;
pub(crate) type CloseFn = unsafe extern "C" fn(u64) -> i32;
pub(crate) type FreeFn = unsafe extern "C" fn(*mut c_void);
pub(crate) type CodeNameFn = unsafe extern "C" fn(i32) -> *const c_char;

/// The six functions every library of the engine exports, under its prefix.
#[derive(Clone, Copy)]
pub(crate) struct Functions {
    pub abi_version: AbiVersionFn,
    pub open: OpenFn,
    pub call: CallFn,
    pub close: CloseFn,
    pub free: FreeFn,
    pub code_name: CodeNameFn,
}

// The libraries build.rs linked: `LINKED`, the functions of each by prefix.
include!(concat!(env!("OUT_DIR"), "/linked.rs"));

/// One library of the engine, bound to its description. Shared: [`Library::open`] and
/// [`Library::load`] answer the same `Arc` for the same library, and a library is never unloaded.
pub struct Library {
    functions: Functions,
    description: Description,
    described: Vec<u8>,
}

impl std::fmt::Debug for Library {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Library")
            .field("name", &self.description.library)
            .field("abi_version", &self.description.abi_version)
            .finish()
    }
}

fn bound() -> &'static Mutex<HashMap<String, Arc<Library>>> {
    static BOUND: OnceLock<Mutex<HashMap<String, Arc<Library>>>> = OnceLock::new();
    BOUND.get_or_init(Default::default)
}

impl Library {
    /// The names of the libraries linked into this program.
    pub fn linked() -> Vec<&'static str> {
        LINKED.iter().map(|(name, _)| *name).collect()
    }

    /// The library `name` (its prefix, such as `ext_ledger`) linked into this program.
    /// `Error::NOT_FOUND` when it is not linked: [`Library::load`] it from a path instead.
    pub fn open(name: &str) -> Result<Arc<Self>, Error> {
        if let Some(library) = bound().lock().unwrap_or_else(|e| e.into_inner()).get(name) {
            return Ok(library.clone());
        }
        let functions = LINKED
            .iter()
            .find(|(linked, _)| *linked == name)
            .map(|(_, f)| *f)
            .ok_or(Error::NOT_FOUND)?;
        Self::bind(name, functions)
    }

    /// The library `name` from the shared library at `path`, loaded into this process once (a
    /// library's initializers run when it loads, and it is never unloaded). `name` is the prefix of
    /// its functions; the library must describe itself by that name.
    pub fn load(name: &str, path: &Path) -> Result<Arc<Self>, Error> {
        if let Some(library) = bound().lock().unwrap_or_else(|e| e.into_inner()).get(name) {
            return Ok(library.clone());
        }
        Self::bind(name, load::functions(name, path)?)
    }

    fn bind(name: &str, functions: Functions) -> Result<Arc<Self>, Error> {
        let described = raw_call(&functions, 0, "describe", b"{}").map_err(|e| match e.code {
            -1 => e,
            code => error_of(&functions, code),
        })?;
        let description: Description =
            serde_json::from_slice(&described).map_err(|_| Error::PROTOCOL)?;
        let abi = unsafe { (functions.abi_version)() };
        if description.library != name
            || description.abi_version != abi
            || !description.objects.contains_key("library")
        {
            return Err(Error::MISMATCH);
        }
        let library = Arc::new(Self {
            functions,
            description,
            described,
        });
        let mut bound = bound().lock().unwrap_or_else(|e| e.into_inner());
        Ok(bound.entry(name.to_owned()).or_insert(library).clone())
    }

    /// The library's prefix, as it names itself.
    pub fn name(&self) -> &str {
        &self.description.library
    }

    /// The library's description of its interface.
    pub fn description(&self) -> &Description {
        &self.description
    }

    /// The description as the library answered it, byte for byte.
    pub fn described(&self) -> &[u8] {
        &self.described
    }

    /// Runs one of the library's own operations (handle 0) with a JSON object in.
    pub fn call(&self, operation: &str, input: &[u8]) -> Result<Vec<u8>, Error> {
        let about = &self.description.objects["library"];
        if !about.serves(operation) {
            return Err(Error::UNSUPPORTED);
        }
        self.raw(0, operation, input)
    }

    /// Opens an object of `kind` from `config` (a JSON object; its "object" member is set to
    /// `kind`). `handlers` serve its events by kind; an event without one is refused (or, when it
    /// asks nothing, dropped). `Error::UNSUPPORTED` for a kind or event the description lacks.
    pub fn open_object(
        self: &Arc<Self>,
        kind: &str,
        config: &[u8],
        handlers: Handlers,
    ) -> Result<Object, Error> {
        Object::open(self, kind, config, handlers, true)
    }

    /// Opens an object with no thread of the binding's own: every operation is a direct call, and
    /// the caller takes `results` and `events` and answers them, watching `notify_fd`.
    pub fn open_raw(self: &Arc<Self>, kind: &str, config: &[u8]) -> Result<Object, Error> {
        Object::open(self, kind, config, Handlers::new(), false)
    }

    /// The name of one of the library's codes; "unknown" for one it does not name.
    pub(crate) fn error(&self, code: i32) -> Error {
        error_of(&self.functions, code)
    }

    pub(crate) fn raw(&self, handle: u64, operation: &str, input: &[u8]) -> Result<Vec<u8>, Error> {
        raw_call(&self.functions, handle, operation, input).map_err(|e| match e.code {
            -1 => e,
            code => self.error(code),
        })
    }

    pub(crate) fn open_handle(&self, config: &[u8]) -> Result<u64, Error> {
        let mut handle = 0;
        let status =
            unsafe { (self.functions.open)(config.as_ptr().cast(), config.len(), &mut handle) };
        if status != 0 {
            return Err(self.error(status));
        }
        Ok(handle)
    }

    pub(crate) fn close_handle(&self, handle: u64) -> Result<(), Error> {
        match unsafe { (self.functions.close)(handle) } {
            0 => Ok(()),
            status => Err(self.error(status)),
        }
    }
}

/// The library's code by its name in the vocabulary.
fn error_of(functions: &Functions, code: i32) -> Error {
    let name = unsafe { (functions.code_name)(code) };
    let name = if name.is_null() {
        "unknown"
    } else {
        // The library's names are static strings, and a library is never unloaded.
        unsafe { CStr::from_ptr(name) }
            .to_str()
            .unwrap_or("unknown")
    };
    Error { code, name }
}

/// One call through the functions; a failure carries the library's code with no name yet.
fn raw_call(
    functions: &Functions,
    handle: u64,
    operation: &str,
    input: &[u8],
) -> Result<Vec<u8>, Error> {
    let op = CString::new(operation).map_err(|_| Error::INVALID)?;
    let input: &[u8] = if input.is_empty() { b"{}" } else { input };
    let mut out: *mut c_char = ptr::null_mut();
    let mut len = 0;
    let status = unsafe {
        (functions.call)(
            handle,
            op.as_ptr(),
            input.as_ptr().cast(),
            input.len(),
            &mut out,
            &mut len,
        )
    };
    let result = if status != 0 {
        Err(Error {
            code: status,
            name: "unknown",
        })
    } else if out.is_null() {
        Ok(b"null".to_vec())
    } else {
        Ok(unsafe { slice::from_raw_parts(out.cast::<u8>(), len) }.to_vec())
    };
    if !out.is_null() {
        unsafe { (functions.free)(out.cast()) };
    }
    result
}
