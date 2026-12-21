//! The engine through any library: binding by name, the description, the library's own
//! operations, the shared names of its codes and the objects it opens, checked against
//! `lib/pledge` (whose objects have the async model) with a library-neutral API.
mod common;
use common::{json, library, repository};
use ext_io::engine::{Error, Handlers, Library};
use std::sync::Arc;

#[test]
fn a_library_binds_to_its_description() {
    let Some(pledge) = library("ext_pledge") else {
        return;
    };
    assert_eq!(pledge.name(), "ext_pledge");
    let description = pledge.description();
    assert_eq!(description.library, "ext_pledge");
    assert!(description.objects.contains_key("library"));
    assert!(description.objects["host"].is_async());
    // The description is the library's own answer, byte for byte, and binding it again is the
    // same library.
    assert_eq!(
        json(pledge.described()),
        json(&pledge.call("describe", b"").unwrap())
    );
    assert!(Arc::ptr_eq(&pledge, &library("ext_pledge").unwrap()));
    // A library is bound by the name it gives itself.
    assert_eq!(Library::open("ext_nothing").err(), Some(Error::NOT_FOUND));
}

#[test]
fn the_library_operations() {
    let Some(pledge) = library("ext_pledge") else {
        return;
    };
    // An operation the description lacks is refused before the library is asked.
    assert_eq!(pledge.call("nothing", b"{}"), Err(Error::UNSUPPORTED));
    // A failure is the library's code by its name in the shared vocabulary.
    let refused = pledge.call("descriptor.validate", b"{}").unwrap_err();
    assert_eq!(refused, Error::INVALID);
    assert_eq!(refused.to_string(), "invalid");
}

#[test]
fn the_endpoint_cases() {
    let Some(pledge) = library("ext_pledge") else {
        return;
    };
    let Some(path) = repository("lib/pledge/testdata/v1/endpoint-cases.json") else {
        return;
    };
    let fixture = json(&std::fs::read(path).unwrap());
    let outcome = |result: Result<Vec<u8>, Error>| match result {
        Ok(_) => "ok".to_owned(),
        Err(e) => e.name.to_owned(),
    };
    let mut failures = Vec::new();
    for case in fixture["cases"].as_array().unwrap() {
        let name = case["name"].as_str().unwrap();
        let endpoint = case["endpoint"].to_string();
        let check = outcome(pledge.call("endpoint.check", endpoint.as_bytes()));
        if check != case["check"] {
            failures.push(format!("{name}: check {check}"));
        }
        let input = serde_json::json!({"endpoint": case["endpoint"], "policy": case["policy"]});
        let validate = outcome(pledge.call("endpoint.validate", input.to_string().as_bytes()));
        if validate != case["validate"] {
            failures.push(format!("{name}: validate {validate}"));
        }
    }
    assert!(failures.is_empty(), "{failures:#?}");
}

#[test]
fn an_object_is_opened_by_its_kind() {
    let Some(pledge) = library("ext_pledge") else {
        return;
    };
    // A kind, or an event of one, the description lacks is refused before the library is asked;
    // the library itself is not an object to open.
    assert_eq!(
        pledge.open_raw("nothing", b"{}").err(),
        Some(Error::UNSUPPORTED)
    );
    assert_eq!(
        pledge.open_raw("library", b"{}").err(),
        Some(Error::UNSUPPORTED)
    );
    let handlers = Handlers::new().on("nothing", |_| Ok(Vec::new()));
    assert_eq!(
        pledge.open_object("registry", b"{}", handlers).err(),
        Some(Error::UNSUPPORTED)
    );
    // A config that is not a JSON object is refused before it reaches the library, and one the
    // library refuses answers its code.
    assert_eq!(
        pledge.open_raw("registry", b"[]").err(),
        Some(Error::INVALID)
    );
    assert_eq!(pledge.open_raw("store", b"{}").err(), Some(Error::INVALID));
}

#[test]
fn the_raw_object() {
    let Some(pledge) = library("ext_pledge") else {
        return;
    };
    let registry = pledge.open_raw("registry", b"").unwrap();
    assert_eq!(registry.kind(), "registry");
    assert!(registry.handle() > 0);
    assert!(registry.notify_fd().unwrap() >= 0);
    assert_eq!(registry.call("register", b"{}"), Err(Error::INVALID));
    assert_eq!(registry.call("nothing", b"{}"), Err(Error::UNSUPPORTED));
    // The async model's own operations are direct calls: an empty queue answers at once.
    let results = registry.call("results", br#"{"timeout_ms":0}"#).unwrap();
    assert_eq!(json(&results), serde_json::json!([]));
    registry.close().unwrap();
    assert_eq!(registry.handle(), 0);
    assert_eq!(registry.call("route", b"{}"), Err(Error::CLOSED));
    registry.close().unwrap();
}

#[test]
fn a_driven_object_submits_its_calls() {
    let Some(pledge) = library("ext_pledge") else {
        return;
    };
    let registry = pledge
        .open_object("registry", b"{}", Handlers::new())
        .unwrap();
    // A refusal travels back through the results the object's thread takes.
    assert_eq!(registry.call("register", b"{}"), Err(Error::INVALID));
    let route = br#"{"name":"a.b","version":"v1","operation":"x","target_name":"c.d","target_version":"v1","target_operation":"y"}"#;
    assert_eq!(registry.call("route", route).map(|_| ()), Ok(()));
    assert_eq!(registry.call("route", route), Err(Error::EXISTS));
    let clone = registry.clone();
    drop(registry);
    assert!(clone.handle() > 0, "a clone keeps the object open");
    assert_eq!(clone.call("route", route), Err(Error::EXISTS));
}
