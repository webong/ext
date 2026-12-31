//! What the engine tests share: a library by name, linked into the test (EXT_ENGINE_LINK when
//! the crate was built) or loaded from the path EXT_ENGINE_LOAD gives it
//! (`ext_pledge=/path/libext_pledge_host.dylib;ext_ledger=...`). A test whose library is
//! neither skips, so `cargo test --features engine` passes on a machine with no C build.
#![allow(dead_code)]
use ext_io::engine::Library;
use std::{
    fs,
    path::{Path, PathBuf},
    sync::{
        atomic::{AtomicUsize, Ordering},
        Arc,
    },
};

pub fn library(name: &str) -> Option<Arc<Library>> {
    if let Ok(library) = Library::open(name) {
        return Some(library);
    }
    let load = std::env::var("EXT_ENGINE_LOAD").unwrap_or_default();
    let path = load.split(';').find_map(|entry| {
        let (prefix, path) = entry.split_once('=')?;
        (prefix.trim() == name).then(|| PathBuf::from(path.trim()))
    });
    match path {
        Some(path) => Some(Library::load(name, &path).unwrap()),
        None => {
            eprintln!(
                "skipped: {name} is neither linked (EXT_ENGINE_LINK) nor named in EXT_ENGINE_LOAD"
            );
            None
        }
    }
}

/// A file of the repository; None (the test skips) when the crate is used without it.
pub fn repository(path: &str) -> Option<PathBuf> {
    let path = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../..")
        .join(path);
    match path.canonicalize() {
        Ok(path) => Some(path),
        Err(_) => {
            eprintln!("skipped: needs the repository's {}", path.display());
            None
        }
    }
}

pub fn json(bytes: &[u8]) -> serde_json::Value {
    serde_json::from_slice(bytes).expect("the library answers JSON")
}

/// A scratch directory removed when it goes out of scope.
pub struct Scratch(pub PathBuf);
impl Scratch {
    pub fn new(what: &str) -> Self {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let path = std::env::temp_dir().join(format!(
            "ext-engine-{what}-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::SeqCst)
        ));
        fs::create_dir_all(&path).unwrap();
        Self(path)
    }
}
impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

/// A guest executable a test names in an environment variable; None (the test skips) without it.
pub fn guest(variable: &str) -> Option<String> {
    match std::env::var(variable) {
        Ok(path) if !path.is_empty() => Some(path),
        _ => {
            eprintln!("skipped: {variable} is not set");
            None
        }
    }
}

/// A file cargo built from the crate's examples, which it does before it runs the tests; None (the
/// test skips) when it did not. Where the test itself is under the target directory differs by
/// cargo version.
pub fn example(file: &str) -> Option<PathBuf> {
    let test = std::env::current_exe().ok()?;
    let path = test
        .ancestors()
        .map(|directory| directory.join("examples").join(file))
        .find(|path| path.is_file());
    if path.is_none() {
        eprintln!("skipped: the example {file} is not built");
    }
    path
}
