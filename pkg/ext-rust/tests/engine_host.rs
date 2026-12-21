//! A host of `lib/pledge` as an engine object: its policy, reverse calls and progress are events
//! served by handlers the description names, its calls are submitted and waited for, so one can be
//! canceled and a host closed under a waiting call. The addon is the C engine's scripted test guest
//! (`lib/pledge/tests/reverse.c`, EXT_REVERSE_TEST_GUEST), or the crate's own `shared` example
//! for the shared-library backend.
mod common;
use common::{guest, json, library, repository};
use ext_io::engine::{Call, Cancel, Error, Event, Handlers, Object, Refusal};
use serde_json::Value;
use std::{
    process::Command,
    sync::{Arc, Mutex},
    thread,
    time::{Duration, Instant},
};

const REQUEST: &str = r#"{"call":{"contract":{"name":"reverse.test","version":"v1"},"operation":"run","payload":{}}}"#;

fn descriptor(guest: &str) -> String {
    let out = Command::new(guest).arg("--descriptor").output().unwrap();
    assert!(out.status.success());
    String::from_utf8(out.stdout).unwrap()
}

/// Handlers that allow what the host is about to admit and send.
fn policy() -> Handlers {
    Handlers::new()
        .on("verify", |_| Ok(Vec::new()))
        .on("authorize", |_| Ok(Vec::new()))
}

/// A started host of the test guest in `mode`; `services` are the host's reverse-call limits.
fn open(guest: &str, mode: &str, services: Option<&str>, handlers: Handlers) -> Object {
    let pledge = library("ext_pledge").unwrap();
    let services = services.map_or(String::new(), |s| format!(r#","services":{s}"#));
    let config = format!(
        r#"{{"descriptor":{},"backend":{{"kind":"process","executable":{},"arguments":["--guest",{}]}},"verify":"event","authorize":"event"{services}}}"#,
        descriptor(guest),
        Value::from(guest),
        Value::from(mode)
    );
    let host = pledge
        .open_object("host", config.as_bytes(), handlers)
        .unwrap();
    host.call("start", b"").unwrap();
    host
}

fn state(host: &Object) -> String {
    json(&host.call("state", b"").unwrap())
        .as_str()
        .unwrap()
        .to_owned()
}

fn body(host: &Object) -> Result<String, Error> {
    host.call("call", REQUEST.as_bytes())
        .map(|b| String::from_utf8(b).unwrap())
}

fn operation(event: &Event<'_>) -> String {
    let data = json(event.data);
    let request = data.get("request").unwrap_or(&data);
    request["operation"].as_str().unwrap_or_default().to_owned()
}

#[derive(Default)]
struct Seen {
    authorized: Vec<String>,
    handled: Vec<String>,
}

/// Reverse calls served by operation; the policy denies "secret" and records what it is shown.
fn services(seen: &Arc<Mutex<Seen>>) -> Handlers {
    let (a, h) = (seen.clone(), seen.clone());
    policy()
        .on("reverse_authorize", move |event| {
            a.lock()
                .unwrap()
                .authorized
                .push(String::from_utf8_lossy(event.data).into_owned());
            assert!(!event.is_canceled());
            if operation(event) == "secret" {
                Err(Refusal::Private)
            } else {
                Ok(Vec::new())
            }
        })
        .on("reverse", move |event| {
            h.lock()
                .unwrap()
                .handled
                .push(String::from_utf8_lossy(event.data).into_owned());
            match operation(event).as_str() {
                "sign" => Ok(br#""signed""#.to_vec()),
                "empty" => Ok(Vec::new()),
                "errok" => Err(Refusal::Public(
                    br#"{"code":"policy","message":"refused for you","retryAfterMilliseconds":5}"#
                        .to_vec(),
                )),
                "fail" => Err(Refusal::Private),
                "notjson" => Ok(b"not json".to_vec()),
                _ => panic!("a handler that panics is a private failure"),
            }
        })
}

const SERVICES: &str = r#"{"timeout_ms":150,"max_payload_bytes":64}"#;

#[test]
fn reverse_calls_are_answered_by_the_handlers() {
    let Some(guest) = guest("EXT_REVERSE_TEST_GUEST") else {
        return;
    };
    let seen = Arc::new(Mutex::new(Seen::default()));
    let host = open(&guest, "call:sign", Some(SERVICES), services(&seen));
    let text = body(&host).unwrap();
    assert!(text.contains(r#""id":"g1","payload":"signed""#), "{text}");
    {
        let seen = seen.lock().unwrap();
        assert_eq!((seen.authorized.len(), seen.handled.len()), (1, 1));
        let request = &seen.handled[0];
        assert!(request.contains(r#""plugin":{"id":"reverse/guest","revision":"r1"}"#));
        assert!(request.contains(r#""surface":"signing""#));
        assert!(request.contains(r#""payload":{"n":1}"#));
        assert!(request.contains(r#""parent":"1""#), "{request}");
    }
    drop(host);
    // Every way a handler can answer, and what the addon sees.
    for (mode, want) in [
        ("call:empty", r#""payload":null"#),
        (
            "call:errok",
            r#""code":"policy","message":"refused for you","retryAfterMilliseconds":5"#,
        ),
        ("call:fail", r#""code":"operation_failed""#),
        ("call:badcase", r#""code":"reverse_undeclared""#),
        // A handler that panics is contained and reaches the addon as the private failure.
        ("call:slow", r#""code":"operation_failed""#),
    ] {
        let host = open(&guest, mode, Some(SERVICES), services(&seen));
        let text = body(&host).unwrap();
        assert!(text.contains(want), "{mode}: {text}");
    }
}

#[test]
fn reverse_policy_and_refusals() {
    let Some(guest) = guest("EXT_REVERSE_TEST_GUEST") else {
        return;
    };
    let seen = Arc::new(Mutex::new(Seen::default()));
    // The policy denies before the handler runs.
    let host = open(&guest, "call:secret", Some(SERVICES), services(&seen));
    assert!(body(&host).unwrap().contains(r#""code":"denied""#));
    assert_eq!(seen.lock().unwrap().handled.len(), 0);
    drop(host);
    // The engine refuses what the addon did not declare without asking.
    seen.lock().unwrap().authorized.clear();
    let host = open(&guest, "call:nothere", Some(SERVICES), services(&seen));
    let text = body(&host).unwrap();
    assert!(text.contains(r#""code":"reverse_undeclared""#), "{text}");
    assert_eq!(seen.lock().unwrap().authorized.len(), 0);
    drop(host);
    // A host that offers no services answers every reverse call as unavailable.
    let host = open(&guest, "call:sign", None, policy());
    let text = body(&host).unwrap();
    assert!(text.contains(r#""code":"reverse_unavailable""#), "{text}");
}

#[test]
fn a_policy_without_a_handler_refuses() {
    let Some(guest) = guest("EXT_REVERSE_TEST_GUEST") else {
        return;
    };
    let pledge = library("ext_pledge").unwrap();
    let config = format!(
        r#"{{"descriptor":{},"backend":{{"kind":"process","executable":{}}},"verify":"event","authorize":"event"}}"#,
        descriptor(&guest),
        Value::from(guest.as_str())
    );
    let host = pledge
        .open_object("host", config.as_bytes(), Handlers::new())
        .unwrap();
    assert!(host.call("start", b"").is_err());
}

#[test]
fn an_addon_that_breaks_the_framing_ends_the_session() {
    let Some(guest) = guest("EXT_REVERSE_TEST_GUEST") else {
        return;
    };
    let seen = Arc::new(Mutex::new(Seen::default()));
    for mode in ["wrongparent", "bad-id", "bad-extra"] {
        let host = open(&guest, mode, Some(SERVICES), services(&seen));
        assert_eq!(body(&host), Err(Error::PROTOCOL), "{mode}");
        assert_ne!(state(&host), "ready", "{mode}");
        assert!(body(&host).is_err(), "{mode}");
    }
}

#[test]
fn progress_events_reach_the_call_before_its_result() {
    let Some(guest) = guest("EXT_REVERSE_TEST_GUEST") else {
        return;
    };
    let seen = Arc::new(Mutex::new(Seen::default()));
    let host = open(&guest, "interleave", Some(SERVICES), services(&seen));
    let events = Arc::new(Mutex::new(Vec::<Value>::new()));
    let sink = events.clone();
    let call = Call {
        handlers: Handlers::new().on("progress", move |event| {
            sink.lock().unwrap().push(json(event.data));
            Ok(Vec::new())
        }),
        ..Call::default()
    };
    let input = REQUEST.replacen('{', r#"{"progress":{},"#, 1);
    let out = String::from_utf8(host.call_with("call", input.as_bytes(), &call).unwrap()).unwrap();
    assert!(out.contains(r#""payload":"signed""#), "{out}");
    {
        let events = events.lock().unwrap();
        let texts: Vec<_> = events.iter().map(|e| e.to_string()).collect();
        assert_eq!(texts.len(), 2, "{texts:?}");
        assert!(texts[0].contains(r#""text":"one""#), "{texts:?}");
        assert!(texts[1].contains(r#""text":"two""#), "{texts:?}");
    }
    // A plain call is the same call without its events; a handler for an event the operation
    // does not raise, or on a call that is not submitted, is refused.
    assert!(body(&host).unwrap().contains(r#""payload":"signed""#));
    assert_eq!(events.lock().unwrap().len(), 2);
    let stray = Call {
        handlers: Handlers::new().on("verify", |_| Ok(Vec::new())),
        ..Call::default()
    };
    assert_eq!(
        host.call_with("call", REQUEST.as_bytes(), &stray).err(),
        Some(Error::UNSUPPORTED)
    );
}

/// A host whose addon makes a reverse call that its handler holds until the call is given up.
fn hanging(guest: &str) -> Object {
    let handlers = policy()
        .on("reverse_authorize", |_| Ok(Vec::new()))
        .on("reverse", |event| {
            while !event.is_canceled() {
                thread::sleep(Duration::from_millis(5));
            }
            Ok(br#""late""#.to_vec())
        });
    open(guest, "call:hang", Some(r#"{"timeout_ms":3000}"#), handlers)
}

#[test]
fn a_canceled_call_ends_canceled() {
    let Some(guest) = guest("EXT_REVERSE_TEST_GUEST") else {
        return;
    };
    let host = hanging(&guest);
    let cancel = Cancel::new();
    let signal = cancel.clone();
    let canceler = thread::spawn(move || {
        thread::sleep(Duration::from_millis(50));
        signal.cancel();
    });
    let started = Instant::now();
    let call = Call {
        timeout: Some(Duration::from_secs(10)),
        cancel: Some(cancel),
        ..Call::default()
    };
    let result = host.call_with("call", REQUEST.as_bytes(), &call);
    canceler.join().unwrap();
    assert_eq!(result, Err(Error::CANCELED));
    assert!(
        started.elapsed() < Duration::from_secs(2),
        "{:?}",
        started.elapsed()
    );
}

#[test]
fn closing_a_host_ends_a_waiting_call_without_waiting_for_it() {
    let Some(guest) = guest("EXT_REVERSE_TEST_GUEST") else {
        return;
    };
    let host = hanging(&guest);
    let caller = host.clone();
    let call = thread::spawn(move || {
        let call = Call {
            timeout: Some(Duration::from_secs(10)),
            ..Call::default()
        };
        caller.call_with("call", REQUEST.as_bytes(), &call)
    });
    thread::sleep(Duration::from_millis(100));
    let started = Instant::now();
    host.close().unwrap();
    assert_eq!(call.join().unwrap(), Err(Error::CLOSED));
    assert!(
        started.elapsed() < Duration::from_secs(2),
        "{:?}",
        started.elapsed()
    );
    assert_eq!(host.handle(), 0);
    assert_eq!(body(&host), Err(Error::CLOSED));
}

#[test]
fn a_host_refuses_a_config_that_is_not_one() {
    let Some(guest) = guest("EXT_REVERSE_TEST_GUEST") else {
        return;
    };
    let pledge = library("ext_pledge").unwrap();
    let config = |descriptor: &str, executable: &str| {
        format!(
            r#"{{"descriptor":{descriptor},"backend":{{"kind":"process","executable":{},"arguments":["--guest","call:sign"]}},"verify":"allow","authorize":"allow"}}"#,
            Value::from(executable)
        )
    };
    assert!(pledge
        .open_raw("host", config("{}", &guest).as_bytes())
        .is_err());
    assert_eq!(
        pledge
            .open_raw("host", config(&descriptor(&guest), "a\0b").as_bytes())
            .err(),
        Some(Error::INVALID)
    );
    let host = pledge
        .open_object(
            "host",
            config(&descriptor(&guest), &guest).as_bytes(),
            Handlers::new(),
        )
        .unwrap();
    assert_eq!(state(&host), "created");
    host.call("start", b"").unwrap();
    assert_eq!(state(&host), "ready");
    assert_eq!(host.call("start", b"").err(), Some(Error::INVALID));
}

/// The crate's own `shared` example: the conformance guest exported through the guest C ABI.
/// Cargo builds the examples before it runs the tests; EXT_SHARED_TEST_GUEST names another.
fn shared_guest() -> Option<std::path::PathBuf> {
    if let Ok(path) = std::env::var("EXT_SHARED_TEST_GUEST") {
        return Some(path.into());
    }
    let examples = std::env::current_exe()
        .ok()?
        .parent()?
        .parent()?
        .join("examples");
    let name = format!(
        "{}shared{}",
        std::env::consts::DLL_PREFIX,
        std::env::consts::DLL_SUFFIX
    );
    let path = examples.join(name);
    if path.exists() {
        Some(path)
    } else {
        eprintln!("skipped: {} is not built", path.display());
        None
    }
}

#[test]
fn a_host_loads_a_shared_library_addon() {
    let Some(pledge) = library("ext_pledge") else {
        return;
    };
    let Some(path) = shared_guest() else { return };
    let Some(descriptor) = repository("lib/pledge/testdata/v1/descriptor.json") else {
        return;
    };
    let config = format!(
        r#"{{"descriptor":{},"backend":{{"kind":"shared_library","path":{}}},"verify":"allow","authorize":"allow"}}"#,
        std::fs::read_to_string(descriptor).unwrap(),
        Value::from(path.to_str().unwrap())
    );
    let host = pledge
        .open_object("host", config.as_bytes(), Handlers::new())
        .unwrap();
    host.call("start", b"").unwrap();
    let call = |operation: &str, payload: &str| {
        let input = format!(
            r#"{{"call":{{"contract":{{"name":"ext.conformance","version":"v1"}},"operation":"{operation}","payload":{payload}}}}}"#
        );
        String::from_utf8(host.call("call", input.as_bytes()).unwrap()).unwrap()
    };
    let echo = call("echo", r#"{"value":7}"#);
    assert!(echo.contains(r#""payload":{"value":7}"#), "{echo}");
    let refused = call("public-error", "null");
    assert!(
        refused.contains(r#""code":"busy""#) && refused.contains(r#""retryAfterMilliseconds":10"#),
        "{refused}"
    );
}
