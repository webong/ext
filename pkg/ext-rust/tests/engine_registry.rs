//! The guest registry of `lib/pledge` as engine objects: the shared cases
//! (`lib/pledge/testdata/v1/registry-cases.json`) against the C engine's relay guest
//! (`lib/pledge/tests/registry.c`, EXT_REGISTRY_TEST_GUEST), started as
//! `<guest> --guest <cases> <name>`. A host is a source of the registry its config names and a
//! target once the registry's `register` names it.
mod common;
use common::{guest, json, library, repository};
use ext_io::engine::{Call, Error, Handlers, Object, Refusal};
use serde_json::{json, Value};
use std::{process::Command, thread, time::Duration};

fn registry() -> Object {
    let pledge = library("ext_pledge").unwrap();
    pledge
        .open_object("registry", b"{}", Handlers::new())
        .unwrap()
}

fn allow(denied: bool) -> impl Fn(&ext_io::engine::Event<'_>) -> Result<Vec<u8>, Refusal> {
    move |_| {
        if denied {
            Err(Refusal::Private)
        } else {
            Ok(Vec::new())
        }
    }
}

/// Opens the named relay guest as a source of `registry` and starts it.
fn open(
    guest: &str,
    cases: &str,
    name: &str,
    registry: &Object,
    deny_forward: bool,
    deny_reverse: bool,
) -> Object {
    let out = Command::new(guest)
        .args(["--descriptor", cases, name])
        .output()
        .unwrap();
    assert!(out.status.success());
    let config = json!({
        "descriptor": json(&out.stdout),
        "backend": {"kind": "process", "executable": guest, "arguments": ["--guest", cases, name]},
        "verify": "allow",
        "authorize": "event",
        "registry": registry.handle(),
        "services": {},
    });
    let handlers = Handlers::new()
        .on("authorize", allow(deny_forward))
        .on("reverse_authorize", allow(deny_reverse));
    let pledge = library("ext_pledge").unwrap();
    let host = pledge
        .open_object("host", config.to_string().as_bytes(), handlers)
        .unwrap();
    host.keep(registry);
    host.call("start", b"").unwrap();
    host
}

fn register(registry: &Object, contract: &str, host: &Object) -> Result<(), Error> {
    let input = json!({"name": contract, "version": "v1", "target": host.handle()});
    registry
        .call("register", input.to_string().as_bytes())
        .map(drop)
}

fn unregister(registry: &Object, contract: &str) -> Result<(), Error> {
    let input = json!({"name": contract, "version": "v1"});
    registry
        .call("unregister", input.to_string().as_bytes())
        .map(drop)
}

fn route(registry: &Object, from: (&str, &str), to: (&str, &str)) -> Result<(), Error> {
    let input = json!({"name": from.0, "version": "v1", "operation": from.1,
        "target_name": to.0, "target_version": "v1", "target_operation": to.1});
    registry
        .call("route", input.to_string().as_bytes())
        .map(drop)
}

fn call(
    host: &Object,
    contract: &str,
    operation: &str,
    payload: &Value,
    timeout: Duration,
) -> Value {
    let input = json!({"call": {"contract": {"name": contract, "version": "v1"}, "operation": operation, "payload": payload}});
    let call = Call {
        timeout: Some(timeout),
        ..Call::default()
    };
    let out = host
        .call_with("call", input.to_string().as_bytes(), &call)
        .unwrap();
    json(&out)["payload"].clone()
}

fn names(v: &Value) -> Vec<String> {
    v.as_array()
        .map(|a| {
            a.iter()
                .filter_map(|s| s.as_str().map(String::from))
                .collect()
        })
        .unwrap_or_default()
}

fn setup() -> Option<(String, String)> {
    let guest = guest("EXT_REGISTRY_TEST_GUEST")?;
    library("ext_pledge")?;
    let cases = repository("lib/pledge/testdata/v1/registry-cases.json")?;
    Some((guest, cases.to_string_lossy().into_owned()))
}

#[test]
fn registry_cases() {
    let Some((guest, path)) = setup() else { return };
    let cases = json(&std::fs::read(&path).unwrap());
    let guests = cases["guests"].as_object().unwrap();
    let mut failures = Vec::new();
    for case in cases["cases"].as_array().unwrap() {
        let name = case["name"].as_str().unwrap();
        let registry = registry();
        let (fdeny, rdeny) = (names(&case["forwardDeny"]), names(&case["reverseDeny"]));
        let hosts: Vec<(String, String, Object)> = guests
            .iter()
            .map(|(g, contract)| {
                let contract = contract.as_str().unwrap().to_owned();
                let host = open(
                    &guest,
                    &path,
                    g,
                    &registry,
                    fdeny.contains(g),
                    rdeny.contains(g),
                );
                register(&registry, &contract, &host).unwrap();
                (g.clone(), contract, host)
            })
            .collect();
        for e in cases["edges"].as_array().unwrap() {
            let end = |v: &Value| {
                (
                    v["name"].as_str().unwrap().to_owned(),
                    v["operation"].as_str().unwrap().to_owned(),
                )
            };
            let (f, t) = (end(&e["from"]), end(&e["to"]));
            route(&registry, (&f.0, &f.1), (&t.0, &t.1)).unwrap();
        }
        for (i, step) in case["steps"].as_array().unwrap().iter().enumerate() {
            if let Some(g) = step["unregister"].as_str() {
                let contract = &hosts.iter().find(|h| h.0 == g).unwrap().1;
                unregister(&registry, contract).unwrap();
                continue;
            }
            let g = step["call"].as_str().unwrap();
            let (_, contract, host) = hosts.iter().find(|h| h.0 == g).unwrap();
            let timeout = Duration::from_millis(step["timeoutMs"].as_u64().unwrap_or(5000));
            let got = call(
                host,
                contract,
                step["operation"].as_str().unwrap(),
                &step["payload"],
                timeout,
            );
            let ok = match step.get("result") {
                Some(want) => &got == want,
                None => names(&step["resultError"])
                    .contains(&got["error"]["code"].as_str().unwrap_or("").to_owned()),
            };
            if !ok {
                failures.push(format!("{name} step {i}: got {got}"));
            }
        }
    }
    assert!(failures.is_empty(), "{failures:#?}");
}

#[test]
fn registry_configuration() {
    let Some((guest, path)) = setup() else { return };
    let registry = registry();
    let b = open(&guest, &path, "b", &registry, false, false);
    assert_eq!(register(&registry, "Not A Name", &b), Err(Error::INVALID));
    assert_eq!(
        register(&registry, "registry.other", &b),
        Err(Error::UNSUPPORTED)
    );
    assert_eq!(register(&registry, "registry.b", &b), Ok(()));
    assert_eq!(register(&registry, "registry.b", &b), Err(Error::EXISTS));
    let (from, to) = (("registry.ask", "echo-b"), ("registry.b", "echo"));
    assert_eq!(route(&registry, from, to), Ok(()));
    assert_eq!(route(&registry, from, to), Err(Error::EXISTS));
    assert_eq!(
        route(
            &registry,
            ("registry.ask", "other"),
            ("registry.b", "Bad Name")
        ),
        Err(Error::INVALID)
    );
    assert_eq!(unregister(&registry, "registry.x"), Err(Error::NOT_FOUND));
    assert_eq!(unregister(&registry, "registry.b"), Ok(()));
    // The registry keeps a host that closes while registered until it is unregistered (the
    // engine holds the target, not the caller's handle).
    assert_eq!(register(&registry, "registry.b", &b), Ok(()));
    drop(b);
    assert_eq!(unregister(&registry, "registry.b"), Ok(()));
    assert_eq!(unregister(&registry, "registry.b"), Err(Error::NOT_FOUND));
}

#[test]
fn registry_routes_from_many_threads() {
    let Some((guest, path)) = setup() else { return };
    let registry = registry();
    let b = open(&guest, &path, "b", &registry, false, false);
    register(&registry, "registry.b", &b).unwrap();
    route(
        &registry,
        ("registry.ask", "echo-b"),
        ("registry.b", "echo"),
    )
    .unwrap();
    let sources: Vec<Object> = (0..4)
        .map(|_| open(&guest, &path, "a", &registry, false, false))
        .collect();
    thread::scope(|s| {
        for a in &sources {
            s.spawn(move || {
                for i in 0..20 {
                    let got = call(
                        a,
                        "registry.a",
                        "relay",
                        &json!({"operation": "echo-b", "payload": i}),
                        Duration::from_secs(10),
                    );
                    assert!(
                        got["payload"] == i || got["error"]["code"] == "reverse_unavailable",
                        "{got}"
                    );
                }
            });
        }
        for _ in 0..10 {
            thread::sleep(Duration::from_millis(5));
            unregister(&registry, "registry.b").unwrap();
            register(&registry, "registry.b", &b).unwrap();
        }
    });
}
