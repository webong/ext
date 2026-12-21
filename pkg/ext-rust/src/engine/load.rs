//! Loading a library of the engine from a shared library at run time: the six functions under its
//! prefix. A loaded library is never unloaded, since its initializers have run.

use super::{AbiVersionFn, CallFn, CloseFn, CodeNameFn, Error, FreeFn, Functions, OpenFn};
use std::{ffi::c_void, path::Path};

pub(super) fn functions(name: &str, path: &Path) -> Result<Functions, Error> {
    if name.is_empty()
        || !name
            .bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')
    {
        return Err(Error::INVALID);
    }
    let library = open(path)?;
    let symbol = |suffix: &str| -> Result<*mut c_void, Error> {
        let p = find(library, &format!("{name}_{suffix}"));
        if p.is_null() {
            Err(Error::UNSUPPORTED)
        } else {
            Ok(p)
        }
    };
    // Each pointer is the named export, whose C signature the interface fixes for every library.
    unsafe {
        Ok(Functions {
            abi_version: std::mem::transmute::<*mut c_void, AbiVersionFn>(symbol("abi_version")?),
            open: std::mem::transmute::<*mut c_void, OpenFn>(symbol("open")?),
            call: std::mem::transmute::<*mut c_void, CallFn>(symbol("call")?),
            close: std::mem::transmute::<*mut c_void, CloseFn>(symbol("close")?),
            free: std::mem::transmute::<*mut c_void, FreeFn>(symbol("free")?),
            code_name: std::mem::transmute::<*mut c_void, CodeNameFn>(symbol("code_name")?),
        })
    }
}

#[cfg(unix)]
fn open(path: &Path) -> Result<*mut c_void, Error> {
    use std::{ffi::CString, os::unix::ffi::OsStrExt};
    extern "C" {
        fn dlopen(path: *const std::ffi::c_char, mode: i32) -> *mut c_void;
    }
    const RTLD_NOW: i32 = 2;
    let path = CString::new(path.as_os_str().as_bytes()).map_err(|_| Error::INVALID)?;
    let handle = unsafe { dlopen(path.as_ptr(), RTLD_NOW) };
    if handle.is_null() {
        Err(Error::NOT_FOUND)
    } else {
        Ok(handle)
    }
}

#[cfg(unix)]
fn find(library: *mut c_void, symbol: &str) -> *mut c_void {
    extern "C" {
        fn dlsym(handle: *mut c_void, symbol: *const std::ffi::c_char) -> *mut c_void;
    }
    match std::ffi::CString::new(symbol) {
        Ok(symbol) => unsafe { dlsym(library, symbol.as_ptr()) },
        Err(_) => std::ptr::null_mut(),
    }
}

#[cfg(windows)]
fn open(path: &Path) -> Result<*mut c_void, Error> {
    use std::os::windows::ffi::OsStrExt;
    extern "system" {
        fn LoadLibraryExW(path: *const u16, file: *mut c_void, flags: u32) -> *mut c_void;
    }
    // The library's own directory and the system's for its dependencies, never the working directory.
    const SEARCH: u32 = 0x0000_0100 | 0x0000_1000;
    let wide: Vec<u16> = path.as_os_str().encode_wide().chain(Some(0)).collect();
    let handle = unsafe { LoadLibraryExW(wide.as_ptr(), std::ptr::null_mut(), SEARCH) };
    if handle.is_null() {
        Err(Error::NOT_FOUND)
    } else {
        Ok(handle)
    }
}

#[cfg(windows)]
fn find(library: *mut c_void, symbol: &str) -> *mut c_void {
    extern "system" {
        fn GetProcAddress(module: *mut c_void, name: *const std::ffi::c_char) -> *mut c_void;
    }
    match std::ffi::CString::new(symbol) {
        Ok(symbol) => unsafe { GetProcAddress(library, symbol.as_ptr()) },
        Err(_) => std::ptr::null_mut(),
    }
}

#[cfg(not(any(unix, windows)))]
fn open(_: &Path) -> Result<*mut c_void, Error> {
    Err(Error::UNSUPPORTED)
}

#[cfg(not(any(unix, windows)))]
fn find(_: *mut c_void, _: &str) -> *mut c_void {
    std::ptr::null_mut()
}
