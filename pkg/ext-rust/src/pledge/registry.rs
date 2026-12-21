//! The guest registry: one guest's reverse calls served by forward calls to another.
use crate::pledge::{json, object, Error, Host, ReverseAuthorize};
use std::{sync::Arc, time::Duration};
/// The policy and bounds of a registry source: its reverse calls are authorized
/// by `authorize` and served by the registry. Zero bounds use the defaults
/// (30 s, 1 MiB, 4).
pub struct RegistrySource {
    pub authorize: ReverseAuthorize,
    pub timeout: Duration,
    pub max_payload_bytes: u32,
    pub max_in_flight: u32,
}
/// One end of a registry edge: a contract and an operation in it.
#[derive(Clone, Copy, Debug)]
pub struct Endpoint<'a> {
    pub name: &'a str,
    pub version: &'a str,
    pub operation: &'a str,
}

pub(crate) struct RegistryInner {
    pub(crate) object: object::Object,
}
impl RegistryInner {
    pub(crate) fn unregister(&self, name: &str, version: &str) -> Result<(), Error> {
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
pub struct Registry {
    pub(crate) inner: Arc<RegistryInner>,
}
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
