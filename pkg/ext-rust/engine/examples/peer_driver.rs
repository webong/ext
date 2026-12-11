//! Binding adapter for the shared peer conformance controller.
#[cfg(feature = "guest-only")]
fn main() {
    eprintln!("peer_driver requires the native host library");
    std::process::exit(77);
}

#[cfg(not(feature = "guest-only"))]
fn main() -> std::io::Result<()> {
    use ext_plugin_engine::{ffi, peer::Peer, Error};
    use serde_json::{json, Value};
    use std::{
        collections::{hash_map::Entry, HashMap},
        ffi::CStr,
        io::{self, BufRead, Write},
    };

    fn dispatch(input: Value, peers: &mut HashMap<String, Peer>) -> Result<Value, Error> {
        let name = input["name"].as_str().ok_or(Error::INVALID)?;
        let method = input["method"].as_str().ok_or(Error::INVALID)?;
        let mut params = input.get("input").cloned().unwrap_or_else(|| json!({}));
        if method == "open" {
            let Entry::Vacant(slot) = peers.entry(name.to_owned()) else {
                return Err(Error::EXISTS);
            };
            let config = params.as_object_mut().ok_or(Error::INVALID)?;
            config.insert("object".to_owned(), json!("peer"));
            slot.insert(Peer::open(params.to_string().as_bytes())?);
            return Ok(Value::Null);
        }
        if method == "close" {
            peers.remove(name).ok_or(Error::NOT_FOUND)?.close()?;
            return Ok(Value::Null);
        }
        let peer = peers.get(name).ok_or(Error::NOT_FOUND)?;
        let encoded = params.to_string();
        match method {
            "start" => peer.start(encoded.as_bytes())?,
            "status" => return decode(peer.status()?),
            "events" => {
                let number = |name| match params.get(name) {
                    Some(value) => value
                        .as_u64()
                        .and_then(|n| u32::try_from(n).ok())
                        .ok_or(Error::INVALID),
                    None => Ok(0),
                };
                return decode(peer.events(number("timeout_ms")?, number("max")?)?);
            }
            "answer" => peer.answer(encoded.as_bytes())?,
            "stop" => peer.stop()?,
            _ => return Err(Error::INVALID),
        }
        Ok(Value::Null)
    }

    fn decode(bytes: Vec<u8>) -> Result<Value, Error> {
        serde_json::from_slice(&bytes).map_err(|_| Error::PROTOCOL)
    }

    let mut peers = HashMap::new();
    let mut stdout = io::stdout().lock();
    for line in io::stdin().lock().lines() {
        let result = serde_json::from_str(&line?)
            .map_err(|_| Error::INVALID)
            .and_then(|request| dispatch(request, &mut peers));
        let reply = match result {
            Ok(result) => json!({"status": "ok", "result": result}),
            Err(error) => {
                let code = unsafe { CStr::from_ptr(ffi::ext_plugin_code_name(error.0)) };
                json!({"status": code.to_string_lossy(), "diagnostic": error.to_string()})
            }
        };
        writeln!(stdout, "{reply}")?;
        stdout.flush()?;
    }
    Ok(())
}
