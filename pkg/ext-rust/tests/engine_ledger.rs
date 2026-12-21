//! `lib/ledger` through the same engine API as every library: a memory store, an object that
//! depends on it, and a process the supervisor starts and stops (issue #320).
mod common;
use common::{json, library};
use ext_io::engine::{Call, Error};
use serde_json::json;
use std::time::Duration;

#[test]
fn a_memory_store_and_its_dependants() {
    let Some(ledger) = library("ext_ledger") else {
        return;
    };
    // Ledger objects are synchronous: the description gives them no async model.
    assert!(!ledger.description().objects["store"].is_async());
    let store = ledger
        .open_raw("store", br#"{"backend":"memory"}"#)
        .unwrap();
    let schema = br#"{"schema":{"namespace":"demo","version":"1"}}"#;
    store.call("register", schema).unwrap();
    let watch = ledger
        .open_raw(
            "watch",
            json!({"store": store.handle(), "namespace": "demo", "buffer": 8})
                .to_string()
                .as_bytes(),
        )
        .unwrap();
    watch.keep(&store);
    let apply =
        br#"{"transaction":{"namespace":"demo","vertices":[{"id":"a","kind":"demo/node"}]}}"#;
    assert!(json(&store.call("apply", apply).unwrap())["cursor"].is_number());
    let vertex = json(
        &store
            .call("get_vertex", br#"{"namespace":"demo","id":"a"}"#)
            .unwrap(),
    );
    assert_eq!(vertex["kind"], "demo/node", "{vertex}");
    let missing = br#"{"namespace":"demo","id":"missing"}"#;
    assert_eq!(
        store.call("get_vertex", missing).err(),
        Some(Error::NOT_FOUND)
    );
    // The watch sees the change.
    let next = watch.call("next", br#"{"timeout_ms":1000}"#).unwrap();
    assert!(String::from_utf8_lossy(&next).contains(r#""a""#));
    // The library refuses to close the store under the watch, and the store stays open; the
    // watch keeps it open until the watch itself closes.
    assert_eq!(store.close(), Err(Error::BUSY));
    assert!(store.handle() > 0);
    assert_eq!(watch.close(), Ok(()));
    assert_eq!(store.close(), Ok(()));
    assert_eq!(store.handle(), 0);
}

#[test]
fn a_supervised_process_starts_and_stops() {
    let Some(ledger) = library("ext_ledger") else {
        return;
    };
    if cfg!(windows) {
        return;
    }
    let store = ledger
        .open_raw("store", br#"{"backend":"memory"}"#)
        .unwrap();
    let config =
        json!({"store": store.handle(), "options": {"runtime_id": "ext-rust-engine-test"}});
    let supervisor = ledger
        .open_raw("supervisor", config.to_string().as_bytes())
        .unwrap();
    supervisor.keep(&store);
    let spec = json!({"spec": {"artifact": {"id": "sleeper", "revision": "1"}, "command": "/bin/sleep", "args": ["30"]}});
    let started = json(
        &supervisor
            .call("start", spec.to_string().as_bytes())
            .unwrap(),
    );
    let id = started["id"].as_str().unwrap().to_owned();
    let wait = Call {
        timeout: Some(Duration::from_secs(10)),
        ..Call::default()
    };
    let running = supervisor
        .call_with(
            "await",
            json!({"id": id, "states": ["running", "ready"]})
                .to_string()
                .as_bytes(),
            &wait,
        )
        .unwrap();
    assert!(
        json(&running)["pid"].as_i64().unwrap() > 0,
        "{}",
        String::from_utf8_lossy(&running)
    );
    supervisor
        .call_with("stop", json!({"id": id}).to_string().as_bytes(), &wait)
        .unwrap();
    let stopped = json(
        &supervisor
            .call("instance", json!({"id": id}).to_string().as_bytes())
            .unwrap(),
    );
    assert_ne!(stopped["state"], "running", "{stopped}");
}
