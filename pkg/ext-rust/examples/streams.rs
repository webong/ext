//! An addon with event streams, which a host reads through the engine (`tests/engine_stream.rs`).
//! Its parameters say what the work does: `{"count": n}` writes 1 to n and `{"echo": true}`
//! answers each input; `{"fail": "code"}` ends with that error and
//! `{"refuse": "code"}` does not start.
use ext_io::addon::*;
use serde_json::Value;
use std::sync::Arc;

fn work(parameters: Value, stream: EventStream) -> WorkResult {
    for n in 1..=parameters["count"].as_u64().unwrap_or(0) {
        stream.write(n)?;
    }
    if parameters["echo"] == true {
        while let Ok(value) = stream.input() {
            stream.write(value)?;
        }
    }
    match parameters["fail"].as_str() {
        None => Ok(()),
        Some(code) => Err(Error::Remote(RemoteError {
            code: code.into(),
            message: "the work was told to fail".into(),
            retry_after_milliseconds: 0,
        })
        .into()),
    }
}

fn main() -> std::result::Result<(), Box<dyn std::error::Error>> {
    let mut registry = Registry::new(Identity {
        id: "example/streams".into(),
        revision: "1".into(),
        version: String::new(),
    })?;
    let streams = EventStreams::new(EventStreamOptions::default(), |parameters| {
        if let Some(code) = parameters["refuse"].as_str() {
            return Err(Error::Remote(RemoteError {
                code: code.into(),
                message: "told to refuse".into(),
                retry_after_milliseconds: 0,
            }));
        }
        Ok(move |stream: EventStream| work(parameters, stream))
    })?;
    streams.register(&mut registry)?;
    if std::env::args().nth(1).as_deref() == Some("--descriptor") {
        println!("{}", serde_json::to_string(&registry.descriptor())?);
        return Ok(());
    }
    // This example allows every call its descriptor lists; a real addon decides here.
    serve_stdio(&registry.guest(Arc::new(|_| Ok(())))?)?;
    Ok(())
}
