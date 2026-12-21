//! The package store of the C engine: install, upgrade, replace, remove and load
//! reviewed `ext.io/v1` packages under a root the application supplies (see
//! `ext_store_*` in lib/pledge/services.md). A package is its `plugin.json`
//! manifest and the artifacts it lists, in a directory named by the package id.
//! The store copies and re-verifies content; it never runs it or grants
//! authority. A missing root is an empty store, made by the first install.
//! Calls on one [`Store`] are serialized by the engine; several processes
//! mutating one root coordinate with [`Writer`] or [`Store::with_writer`].
//!
//! Failures are statuses: [`Error::INVALID`] for a package, id or directory that
//! is not valid or an artifact over a limit, [`Error::MISMATCH`] for an artifact
//! whose digest differs or an upgrade that changes the id or contracts,
//! [`Error::EXISTS`] for an install over an installed id and
//! [`Error::NOT_FOUND`] for an id that is not installed.
//!
//! The whole-root reports ([`Store::list`], [`Store::verify`],
//! [`Store::list_unverified`]) and the read-only [`Layered`] view return the
//! engine's JSON as it is, as `load` returns `plugin.json`, so a caller parses
//! it with its own JSON library; the shapes are in `ext_pledge_store_list` of
//! lib/pledge/include/ext_pledge_host.h.
//!
//! [`Store::resolve_entrypoint`] is the discovery of a reviewed package's entrypoint,
//! returning the same kind of JSON.
use crate::pledge::{check, cstring, ffi, output, Error};
use std::{
    ffi::{c_char, c_void, CString},
    ptr,
};

/// Bounds on one artifact file (a file inside a tree counts too), on the files
/// in one tree, on the bytes of one tree and on an archive file that
/// [`Store::install_archive`] reads. Zero takes the default: 4 GiB, 250000
/// files, 16 GiB and 512 MiB. An archive's extracted entries count toward the
/// first three.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Limits {
    pub max_artifact_bytes: u64,
    pub max_tree_files: u32,
    pub max_tree_bytes: u64,
    pub max_archive_bytes: u64,
}

/// The platform an entrypoint is chosen for, named as Go's `runtime.GOOS` and
/// `runtime.GOARCH` are (`linux`, `darwin`, `windows`, `arm64`, `amd64`, ...). A name left
/// `None` is that of the platform the engine was built for.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Platform<'a> {
    pub os: Option<&'a str>,
    pub arch: Option<&'a str>,
}

/// Owns EXT_HOME's cross-process package writer lock. Drop releases it; use
/// [`Writer::close`] to observe release errors. Acquisition never waits or
/// recovers abandoned locks by age. A replaced lock is never deleted.
#[derive(Debug)]
pub struct Writer {
    handle: u64,
}
impl Writer {
    pub fn acquire(home: &str) -> Result<Self, Error> {
        // Encode a JSON string without adding a serializer dependency to the binding.
        let mut config = String::from("{\"object\":\"package_writer\",\"root\":\"");
        for ch in home.chars() {
            match ch {
                '\"' => config.push_str("\\\""),
                '\\' => config.push_str("\\\\"),
                '\0'..='\u{1f}' => {
                    use std::fmt::Write;
                    write!(&mut config, "\\u{:04x}", ch as u32).unwrap();
                }
                _ => config.push(ch),
            }
        }
        config.push_str("\"}");
        let mut handle = 0;
        check(unsafe { ffi::ext_pledge_open(config.as_ptr().cast(), config.len(), &mut handle) })?;
        Ok(Self { handle })
    }
    /// Consumes the handle even if native release reports an ownership mismatch.
    pub fn close(mut self) -> Result<(), Error> {
        self.release()
    }
    fn release(&mut self) -> Result<(), Error> {
        let handle = std::mem::take(&mut self.handle);
        if handle == 0 {
            return Ok(());
        }
        check(unsafe { ffi::ext_pledge_close(handle) })
    }
}
impl Drop for Writer {
    fn drop(&mut self) {
        let _ = self.release();
    }
}

/// An open package store. Dropping it releases the engine's handle.
pub struct Store {
    handle: *mut c_void,
    max_archive_bytes: u64,
}
// The engine serializes calls on one store.
unsafe impl Send for Store {}
unsafe impl Sync for Store {}

type Put = unsafe extern "C" fn(*mut c_void, *const std::ffi::c_char, u32, *mut ffi::Buffer) -> i32;

impl Store {
    /// Returns a store rooted at `root`, which need not exist yet.
    pub fn open(root: &str, limits: Limits) -> Result<Self, Error> {
        Self::open_with_manifest(root, limits, "plugin.json")
    }
    /// Opens packages using a host-selected relative manifest path.
    pub fn open_with_manifest(root: &str, limits: Limits, manifest: &str) -> Result<Self, Error> {
        let manifest = cstring(manifest)?;
        let layout = ffi::StoreLayout {
            manifest_path: manifest.as_ptr(),
            fallback_path: ptr::null(),
        };
        let root = cstring(root)?;
        let raw = ffi::StoreLimits {
            max_artifact_bytes: limits.max_artifact_bytes,
            max_tree_files: limits.max_tree_files,
            max_tree_bytes: limits.max_tree_bytes,
        };
        let mut handle = ptr::null_mut();
        check(unsafe {
            ffi::ext_pledge_store_open_with_layout(root.as_ptr(), &raw, &layout, &mut handle)
        })?;
        Ok(Self {
            handle,
            max_archive_bytes: limits.max_archive_bytes,
        })
    }
    /// Coordinates a complete store read/modify/write operation with other hosts.
    /// `home` is the shared EXT_HOME, not this store's package directory. The
    /// callback may use other stores and trust records under that same home.
    /// Errors and unwinding release ownership; a successful callback reports
    /// any release failure. Nested acquisition of the same home returns EXISTS.
    pub fn with_writer<T>(
        &self,
        home: &str,
        operation: impl FnOnce(&Self) -> Result<T, Error>,
    ) -> Result<T, Error> {
        let writer = Writer::acquire(home)?;
        let result = operation(self);
        let released = writer.close();
        match result {
            Err(error) => Err(error),
            Ok(value) => released.map(|()| value),
        }
    }

    fn put(&self, call: Put, source: &str, preserve_executable: bool) -> Result<Vec<u8>, Error> {
        let source = cstring(source)?;
        let flags = if preserve_executable {
            ffi::STORE_PRESERVE_EXECUTABLE
        } else {
            0
        };
        output(|manifest| unsafe { call(self.handle, source.as_ptr(), flags, manifest) })
    }
    /// Copies the package in the directory `source` into the store, never over an
    /// installed id, and returns the installed `plugin.json`, byte for byte as the
    /// source had it. With `preserve_executable` a file artifact that is
    /// executable in the source stays so; entrypoints and executable files in
    /// trees always do.
    pub fn install(&self, source: &str, preserve_executable: bool) -> Result<Vec<u8>, Error> {
        self.put(ffi::ext_pledge_store_install, source, preserve_executable)
    }
    /// Replaces an installed package with a new revision of the same id and
    /// contracts. The previous installation survives any failure.
    pub fn upgrade(&self, source: &str, preserve_executable: bool) -> Result<Vec<u8>, Error> {
        self.put(ffi::ext_pledge_store_upgrade, source, preserve_executable)
    }
    /// Installs or replaces the package of the source's id, whatever its contracts.
    pub fn replace(&self, source: &str, preserve_executable: bool) -> Result<Vec<u8>, Error> {
        self.put(ffi::ext_pledge_store_replace, source, preserve_executable)
    }
    /// Installs the package in the archive file `archive`, or upgrades the
    /// installed package of the same id to it, as [`Store::upgrade`] does, and
    /// returns the installed `plugin.json`. The archive is a zip, a
    /// gzip-compressed tar or a plain tar, told apart by its content, and must
    /// have the SHA-256 `sha256` (64 hexadecimal characters in either case),
    /// checked before anything is extracted. With `id` the archive must hold that
    /// package. The file is bounded by [`Limits::max_archive_bytes`] and
    /// extraction by the other limits; only directories and regular files are
    /// written, and `plugin.json` is at the top of the archive or in its one
    /// top-level directory. What was extracted is installed like a directory.
    ///
    /// A successful install leaves a receipt (see [`Store::receipt`]). When the
    /// receipt of the installed package names this digest and the revision
    /// installed now, and the package still verifies, the call returns it
    /// without opening the archive.
    ///
    /// Failures, besides those of install and upgrade: [`Error::MISMATCH`] for a
    /// digest that differs, an archive that holds another package than `id`, or
    /// other content at the installed revision; [`Error::INVALID`] for an archive
    /// over a limit, an entry that is a link, a special file or a path that is
    /// not safe on every platform, or a zip in the zip64 form;
    /// [`Error::UNSUPPORTED`] for a format that is not read (zstd, xz, bzip2);
    /// [`Error::MISSING`] for an archive that is not there. Downloading is the
    /// application's, or `download::Downloader`'s with the `download` feature.
    pub fn install_archive(
        &self,
        archive: &str,
        sha256: &str,
        id: Option<&str>,
        preserve_executable: bool,
    ) -> Result<Vec<u8>, Error> {
        if archive.is_empty() || archive.contains("://") {
            return Err(Error::INVALID);
        }
        let archive = cstring(archive)?;
        let sha256 = cstring(sha256)?;
        let id = id.map(cstring).transpose()?;
        let id = id.as_ref().map_or(ptr::null(), |id| id.as_ptr());
        let flags = if preserve_executable {
            ffi::STORE_PRESERVE_EXECUTABLE
        } else {
            0
        };
        output(|manifest| unsafe {
            ffi::ext_pledge_store_install_archive(
                self.handle,
                archive.as_ptr(),
                sha256.as_ptr(),
                id,
                flags,
                self.max_archive_bytes,
                manifest,
            )
        })
    }
    /// The archive limit this store was opened with; zero is the default.
    #[cfg_attr(not(feature = "pledge-download"), allow(dead_code))]
    pub(crate) fn max_archive_bytes(&self) -> u64 {
        self.max_archive_bytes
    }
    /// Returns the receipt of an installed package as JSON: `{"id", "revision",
    /// "artifact_sha256"}`, the digest of the archive in lower case.
    /// [`Error::NOT_FOUND`] when no archive install recorded one. It describes
    /// the install that wrote it: compare its revision with the installed
    /// package before relying on it. [`Store::remove`] deletes it.
    pub fn receipt(&self, id: &str) -> Result<Vec<u8>, Error> {
        let id = cstring(id)?;
        output(|receipt| unsafe {
            ffi::ext_pledge_store_receipt(self.handle, id.as_ptr(), receipt)
        })
    }
    /// Deletes one installed package and its receipt.
    pub fn remove(&self, id: &str) -> Result<(), Error> {
        let id = cstring(id)?;
        check(unsafe { ffi::ext_pledge_store_remove(self.handle, id.as_ptr()) })
    }
    /// Reads and verifies one installed package and returns its `plugin.json`.
    pub fn load(&self, id: &str) -> Result<Vec<u8>, Error> {
        let id = cstring(id)?;
        output(|manifest| unsafe { ffi::ext_pledge_store_load(self.handle, id.as_ptr(), manifest) })
    }
    /// Lists the installed package ids in byte order without reading or verifying
    /// any package. Staging directories are skipped; any other entry that is not a
    /// package directory is [`Error::INVALID`].
    pub fn ids(&self) -> Result<Vec<String>, Error> {
        let json = output(|ids| unsafe { ffi::ext_pledge_store_ids(self.handle, ids) })?;
        // A JSON array of strings; ids hold only [a-z0-9._/-], so nothing is escaped.
        let text = std::str::from_utf8(&json).map_err(|_| Error::INVALID)?;
        let inner = text
            .strip_prefix('[')
            .and_then(|t| t.strip_suffix(']'))
            .ok_or(Error::INVALID)?;
        if inner.is_empty() {
            return Ok(Vec::new());
        }
        inner
            .split(',')
            .map(|item| {
                item.strip_prefix('"')
                    .and_then(|t| t.strip_suffix('"'))
                    .map(str::to_owned)
                    .ok_or(Error::INVALID)
            })
            .collect()
    }
    /// Reads and verifies every package and returns a JSON array of `{id,
    /// directory, layer, manifest}` sorted by id, the manifest being `plugin.json`
    /// as an embedded value. It fails with the status of the first entry that is
    /// not a package directory and of the first package that does not verify.
    pub fn list(&self) -> Result<Vec<u8>, Error> {
        output(|packages| unsafe { ffi::ext_pledge_store_list(self.handle, packages) })
    }
    /// Checks every entry without stopping at a bad one and returns a JSON array
    /// of `{id, directory, layer, status}`, where `status` is the engine status
    /// verifying it gave (0 for verified). It runs nothing and changes nothing.
    pub fn verify(&self) -> Result<Vec<u8>, Error> {
        output(|checks| unsafe { ffi::ext_pledge_store_verify(self.handle, checks) })
    }
    /// Reads only the manifests and checks them against their directory names;
    /// no artifact is read or hashed, so THE RESULT IS UNVERIFIED and must not be
    /// launched or trusted as it stands. Returns `{"packages": [...], "problems":
    /// [...]}` as JSON; a package that cannot be read does not hide the others.
    pub fn list_unverified(&self) -> Result<Vec<u8>, Error> {
        output(|listing| unsafe { ffi::ext_pledge_store_list_unverified(self.handle, listing) })
    }
    /// Chooses the entrypoint the installed package `id` offers for `protocol` on
    /// `platform`, for a package the caller has reviewed, and returns the JSON
    /// `{"name","artifact","path","digest"}`: the entrypoint, its artifact, the
    /// artifact's path under the store and the package digest. The package is read and
    /// verified whole and must serve the exact `contract` and `version`
    /// ([`Error::UNSUPPORTED`] otherwise, as when no entrypoint fits). It is chosen only
    /// when the package digest equals `reviewed_digest` (lowercase hex, as recorded at
    /// review): an empty or changed digest is [`Error::DENIED`], so an installed package is
    /// never trusted for being installed. Nothing is run. The rules, including the score
    /// that picks between entrypoints, are in `ext_pledge_store_resolve_entrypoint` of
    /// lib/pledge/include/ext_pledge_host.h.
    pub fn resolve_entrypoint(
        &self,
        id: &str,
        contract: &str,
        version: &str,
        protocol: &str,
        reviewed_digest: &str,
        platform: Platform<'_>,
    ) -> Result<Vec<u8>, Error> {
        let id = cstring(id)?;
        let contract = cstring(contract)?;
        let version = cstring(version)?;
        let protocol = cstring(protocol)?;
        let digest = cstring(reviewed_digest)?;
        let os = platform.os.map(cstring).transpose()?;
        let arch = platform.arch.map(cstring).transpose()?;
        let os = os.as_ref().map_or(ptr::null(), |name| name.as_ptr());
        let arch = arch.as_ref().map_or(ptr::null(), |name| name.as_ptr());
        output(|entrypoint| unsafe {
            ffi::ext_pledge_store_resolve_entrypoint(
                self.handle,
                id.as_ptr(),
                contract.as_ptr(),
                version.as_ptr(),
                protocol.as_ptr(),
                digest.as_ptr(),
                os,
                arch,
                entrypoint,
            )
        })
    }
}
impl Drop for Store {
    fn drop(&mut self) {
        unsafe { ffi::ext_pledge_store_close(self.handle) }
    }
}

/// A read-only view over several roots in priority order, highest first, such as
/// a user root before a system root. An id is served from the first root that
/// holds it; a copy in a lower root is shadowed and never read. If the winning
/// copy does not verify, [`Layered::load`] and the reports fail instead of
/// falling back to a lower one. The view never writes, so a system root is never
/// created or modified through it. Roots are compared as cleaned paths: a repeated
/// root, an empty one, or no root at all is [`Error::INVALID`].
pub struct Layered(*mut c_void);
// Each root is a store whose calls the engine serializes.
unsafe impl Send for Layered {}
unsafe impl Sync for Layered {}

impl Layered {
    /// Returns a view over `roots`, which need not exist.
    pub fn open(roots: &[&str], limits: Limits) -> Result<Self, Error> {
        Self::open_with_manifest(roots, limits, "plugin.json")
    }
    pub fn open_with_manifest(
        roots: &[&str],
        limits: Limits,
        manifest: &str,
    ) -> Result<Self, Error> {
        let manifest = cstring(manifest)?;
        let layout = ffi::StoreLayout {
            manifest_path: manifest.as_ptr(),
            fallback_path: ptr::null(),
        };
        let owned = roots
            .iter()
            .map(|root| cstring(root))
            .collect::<Result<Vec<CString>, Error>>()?;
        let pointers: Vec<*const c_char> = owned.iter().map(|root| root.as_ptr()).collect();
        let raw = ffi::StoreLimits {
            max_artifact_bytes: limits.max_artifact_bytes,
            max_tree_files: limits.max_tree_files,
            max_tree_bytes: limits.max_tree_bytes,
        };
        let mut handle = ptr::null_mut();
        check(unsafe {
            ffi::ext_pledge_layered_open_with_layout(
                pointers.as_ptr(),
                pointers.len(),
                &raw,
                &layout,
                &mut handle,
            )
        })?;
        Ok(Self(handle))
    }
    /// Reads and verifies the package from the first root that holds `id` and
    /// returns its `plugin.json` and the position of that root.
    /// [`Error::NOT_FOUND`] means no root holds it.
    pub fn load(&self, id: &str) -> Result<(Vec<u8>, usize), Error> {
        let id = cstring(id)?;
        let mut layer = 0usize;
        let manifest = output(|m| unsafe {
            ffi::ext_pledge_layered_load(self.0, id.as_ptr(), m, &mut layer)
        })?;
        Ok((manifest, layer))
    }
    /// As [`Store::list`] over every root, one line per id from the root that serves it.
    pub fn list(&self) -> Result<Vec<u8>, Error> {
        output(|packages| unsafe { ffi::ext_pledge_layered_list(self.0, packages) })
    }
    /// As [`Store::verify`] over every root.
    pub fn verify(&self) -> Result<Vec<u8>, Error> {
        output(|checks| unsafe { ffi::ext_pledge_layered_verify(self.0, checks) })
    }
    /// As [`Store::list_unverified`] over every root; the result is unverified.
    pub fn list_unverified(&self) -> Result<Vec<u8>, Error> {
        output(|listing| unsafe { ffi::ext_pledge_layered_list_unverified(self.0, listing) })
    }
}
impl Drop for Layered {
    fn drop(&mut self) {
        unsafe { ffi::ext_pledge_layered_close(self.0) }
    }
}
