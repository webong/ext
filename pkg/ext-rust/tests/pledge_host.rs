//! A host over the described interface: its calls run on the engine's pool and one dispatcher
//! thread serves its questions, so a call can be canceled, a host closed under a waiting call, and
//! the raw object driven directly. The plugin is the C engine's scripted test guest
//! (`lib/pledge/tests/reverse.c`); set EXT_REVERSE_TEST_GUEST to the built `ext_reverse_test`.
use ext_io::pledge::{
    object::Object, CallOptions, Cancellation, Error, Host, Process, ReverseReply, Services,
};
use std::{
    process::Command,
    sync::Arc,
    thread,
    time::{Duration, Instant},
};

const REQUEST: &[u8] =
    br#"{"contract":{"name":"reverse.test","version":"v1"},"operation":"run","payload":{}}"#;

fn guest() -> Option<String> {
    match std::env::var("EXT_REVERSE_TEST_GUEST") {
        Ok(path) if !path.is_empty() => Some(path),
        _ => {
            eprintln!("skipped: EXT_REVERSE_TEST_GUEST is not set");
            None
        }
    }
}

/// A host whose plugin makes a reverse call that its hook holds until the call is given up.
fn hanging(guest: &str) -> Host {
    let descriptor = Command::new(guest)
        .arg("--descriptor")
        .output()
        .unwrap()
        .stdout;
    let host = Host::process(
        Process {
            executable: guest,
            arguments: &["--guest", "call:hang"],
            environment: &[],
        },
        &descriptor,
        Box::new(|_| Ok(())),
        Box::new(|_| Ok(())),
    )
    .unwrap()
    .with_services(Services {
        authorize: Box::new(|_| Ok(())),
        handle: Box::new(|call| {
            while !call.is_canceled() {
                thread::sleep(Duration::from_millis(5));
            }
            Ok(ReverseReply::Payload(b"\"late\"".to_vec()))
        }),
        timeout: Duration::from_secs(3),
        max_payload_bytes: 0,
        max_in_flight: 0,
    })
    .unwrap();
    host.start(CallOptions::default()).unwrap();
    host
}

#[test]
fn a_canceled_call_ends_canceled() {
    let Some(guest) = guest() else { return };
    let host = hanging(&guest);
    let cancel = Arc::new(Cancellation::new().unwrap());
    let signal = cancel.clone();
    let canceler = thread::spawn(move || {
        thread::sleep(Duration::from_millis(50));
        signal.cancel();
    });
    let started = Instant::now();
    let result = host.call(
        REQUEST,
        CallOptions {
            timeout: Duration::from_secs(10),
            cancel: Some(&cancel),
        },
    );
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
    let Some(guest) = guest() else { return };
    let host = Arc::new(hanging(&guest));
    let caller = host.clone();
    let call = thread::spawn(move || {
        caller.call(
            REQUEST,
            CallOptions {
                timeout: Duration::from_secs(10),
                cancel: None,
            },
        )
    });
    thread::sleep(Duration::from_millis(100));
    let started = Instant::now();
    host.close();
    assert_eq!(call.join().unwrap(), Err(Error::CLOSED));
    assert!(
        started.elapsed() < Duration::from_secs(2),
        "{:?}",
        started.elapsed()
    );
    assert_eq!(host.state(), 3);
    assert_eq!(
        host.call(REQUEST, CallOptions::default()),
        Err(Error::CLOSED)
    );
}

#[test]
fn a_host_is_configured_before_it_opens() {
    let Some(guest) = guest() else { return };
    let descriptor = Command::new(&guest)
        .arg("--descriptor")
        .output()
        .unwrap()
        .stdout;
    let process = || Process {
        executable: &guest,
        arguments: &["--guest", "call:sign"],
        environment: &[],
    };
    // A descriptor that is not one is refused at once, as is a NUL in what the process is given.
    let allow = || -> ext_io::pledge::Policy { Box::new(|_| Ok(())) };
    assert!(Host::process(process(), b"{}", allow(), allow()).is_err());
    assert_eq!(
        Host::process(
            Process {
                executable: "a\0b",
                ..process()
            },
            &descriptor,
            allow(),
            allow()
        )
        .err(),
        Some(Error::INVALID)
    );
    // A host that is open takes no more configuration.
    let host = Host::process(process(), &descriptor, allow(), allow()).unwrap();
    assert_eq!(host.state(), 0);
    host.start(CallOptions::default()).unwrap();
    assert_eq!(host.state(), 1);
    assert_eq!(
        host.with_observer(Box::new(|_| {})).err(),
        Some(Error::SEQUENCE)
    );
}

#[test]
fn the_raw_object() {
    let registry = Object::open(br#"{"object":"registry"}"#).unwrap();
    assert!(registry.handle() > 0);
    assert!(registry.notify_fd().unwrap() >= 0);
    assert_eq!(registry.call("register", b"{}"), Err(Error::INVALID));
    assert_eq!(registry.call("nothing", b"{}"), Err(Error::INVALID));
    registry.close();
    assert_eq!(registry.handle(), 0);
    assert_eq!(registry.call("route", b"{}"), Err(Error::CLOSED));
    assert_eq!(Object::open(b"{}").err(), Some(Error::INVALID));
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
fn a_host_loads_a_shared_library_guest() {
    let Some(path) = shared_guest() else { return };
    let descriptor = include_bytes!("../../../lib/pledge/testdata/v1/descriptor.json");
    let allow = || -> ext_io::pledge::Policy { Box::new(|_| Ok(())) };
    let host = Host::shared_library(path.to_str().unwrap(), descriptor, allow(), allow()).unwrap();
    host.start(CallOptions::default()).unwrap();
    let call = |operation: &str, payload: &str| {
        let input = format!(
            r#"{{"contract":{{"name":"ext.conformance","version":"v1"}},"operation":"{operation}","payload":{payload}}}"#
        );
        String::from_utf8(host.call(input.as_bytes(), CallOptions::default()).unwrap()).unwrap()
    };
    let echo = call("echo", r#"{"value":7}"#);
    assert!(echo.contains(r#""payload":{"value":7}"#), "{echo}");
    let refused = call("public-error", "null");
    assert!(
        refused.contains(r#""code":"busy""#) && refused.contains(r#""retryAfterMilliseconds":10"#),
        "{refused}"
    );
    assert_eq!(
        Host::shared_library("a\0b", descriptor, allow(), allow()).err(),
        Some(Error::INVALID)
    );
}
