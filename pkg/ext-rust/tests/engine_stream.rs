//! The engine's `stream` object, which is how a Rust host reads an addon's event streams: this
//! crate's `streams` example is the addon, so both sides are held to each other.
mod common;
use common::{example, json, library};
use ext_io::engine::{Call, Cancel, Error, Handlers, Object};
use serde_json::{json, Value};
use std::{
    process::Command,
    thread,
    time::{Duration, Instant},
};

/// A started host of the example; None when there is no engine or no example.
fn host() -> Option<Object> {
    let pledge = library("ext_pledge")?;
    let guest = example(&format!("streams{}", std::env::consts::EXE_SUFFIX))?;
    let out = Command::new(&guest).arg("--descriptor").output().unwrap();
    assert!(out.status.success());
    let config = json!({
        "descriptor": json(&out.stdout),
        "backend": {"kind": "process", "executable": guest.to_str().unwrap(), "arguments": []},
        "verify": "allow",
        "authorize": "allow",
    });
    let host = pledge
        .open_object("host", config.to_string().as_bytes(), Handlers::new())
        .unwrap();
    host.call("start", b"").unwrap();
    Some(host)
}

/// A started stream of `host`: a new one from `parameters`, or one `id` names.
fn stream(host: &Object, mut config: Value) -> Object {
    config["host"] = host.handle().into();
    // A read waits for the guest's signal; the timer is too far off to stand in for one.
    config["poll_ms"] = 60_000.into();
    let stream = host
        .library()
        .open_object("stream", config.to_string().as_bytes(), Handlers::new())
        .unwrap();
    stream.keep(host);
    stream.call("start", b"").unwrap();
    stream
}

fn call(stream: &Object, operation: &str, input: Value) -> Result<Value, Error> {
    let answer = stream.call(operation, input.to_string().as_bytes())?;
    Ok(json(&answer))
}

fn read(stream: &Object) -> Value {
    call(stream, "read", json!({})).unwrap()
}

#[test]
fn what_the_addon_says_when_it_refuses_is_the_answer() {
    let Some(host) = host() else { return };
    let config = json!({"host": host.handle(), "parameters": {"refuse": "example/no"}});
    let stream = host
        .library()
        .open_object("stream", config.to_string().as_bytes(), Handlers::new())
        .unwrap();
    stream.keep(&host);
    assert_eq!(
        json(&stream.call("start", b"").unwrap()),
        json!({"error": {"code": "example/no", "message": "told to refuse"}})
    );
}

#[test]
fn a_host_reads_a_stream_to_its_end() {
    let Some(host) = host() else { return };
    let stream = stream(&host, json!({"parameters": {"count": 5000}}));
    let mut seen = 0;
    loop {
        let batch = read(&stream);
        for item in batch["items"].as_array().unwrap() {
            seen += 1;
            assert_eq!(*item, json!({"seq": seen, "value": seen}));
        }
        call(&stream, "ack", json!({"seq": seen})).unwrap();
        if batch["state"] != "running" {
            assert_eq!((seen, &batch["state"]), (5000, &json!("done")));
            break;
        }
    }
    call(&stream, "close", json!({})).unwrap();
}

#[test]
fn a_host_sends_and_stops() {
    let Some(host) = host() else { return };
    let stream = stream(&host, json!({"parameters": {"echo": true}}));
    let started = Instant::now();
    for n in 1..=50 {
        // The read is waiting when the input goes in, so its answer comes by a signal.
        thread::scope(|scope| {
            let reading = scope.spawn(|| read(&stream));
            call(&stream, "send", json!({"value": {"n": n}})).unwrap();
            let batch = reading.join().unwrap();
            assert_eq!(batch["items"], json!([{"seq": n, "value": {"n": n}}]));
        });
    }
    assert!(
        started.elapsed() < Duration::from_secs(30),
        "the signals did not arrive"
    );
    call(&stream, "stop", json!({})).unwrap();
    assert_eq!(read(&stream), json!({"items": [], "state": "stopped"}));
    let refused = call(&stream, "send", json!({"value": 1}));
    assert_eq!(refused.unwrap_err().name, "sequence");
}

#[test]
fn a_read_ends_when_told_to_and_loses_nothing() {
    let Some(host) = host() else { return };
    let stream = stream(&host, json!({"parameters": {"echo": true}}));
    let brief = Call {
        timeout: Some(Duration::from_millis(50)),
        ..Call::default()
    };
    let batch = json(&stream.call_with("read", b"", &brief).unwrap());
    assert_eq!(batch, json!({"items": [], "state": "running"}));
    let cancel = Cancel::new();
    let canceled = Call {
        cancel: Some(cancel.clone()),
        ..Call::default()
    };
    thread::scope(|scope| {
        let reading = scope.spawn(|| stream.call_with("read", b"", &canceled));
        thread::sleep(Duration::from_millis(50));
        cancel.cancel();
        assert_eq!(reading.join().unwrap().err(), Some(Error::CANCELED));
    });
    call(&stream, "send", json!({"value": "kept"})).unwrap();
    assert_eq!(read(&stream)["items"], json!([{"seq": 1, "value": "kept"}]));
}

#[test]
fn a_stream_is_read_on_by_its_id() {
    let Some(host) = host() else { return };
    let first = stream(&host, json!({"parameters": {"count": 3, "fail": "exit_1"}}));
    let limited = call(&first, "read", json!({"limit": 1})).unwrap();
    assert_eq!(limited["items"], json!([{"seq": 1, "value": 1}]));
    let at = call(&first, "position", json!({})).unwrap();
    first.close().unwrap(); // only here: the addon keeps the stream
    let again = stream(
        &host,
        json!({"id": at["id"], "after": at["after"], "input": at["input"]}),
    );
    let mut seen = 1;
    let error = loop {
        let batch = read(&again);
        seen += batch["items"].as_array().unwrap().len();
        if batch["state"] != "running" {
            break batch["error"].clone();
        }
    };
    assert_eq!(seen, 3);
    assert_eq!(error["code"], "exit_1");
    call(&again, "close", json!({})).unwrap();
    let gone = stream(&host, json!({"id": at["id"]}));
    let gone = call(&gone, "read", json!({}));
    assert_eq!(gone.unwrap_err().name, "not_found");
}

#[test]
fn a_stream_ends_with_its_host() {
    let Some(host) = host() else { return };
    let stream = stream(&host, json!({"parameters": {"echo": true}}));
    thread::scope(|scope| {
        let reading = scope.spawn(|| call(&stream, "read", json!({})));
        thread::sleep(Duration::from_millis(50));
        stream.close().unwrap();
        assert!(reading.join().unwrap().is_err());
    });
    host.close().unwrap();
}
