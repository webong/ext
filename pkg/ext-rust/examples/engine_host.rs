//! A host of `lib/pledge` through the library-neutral engine: the library is chosen by name, and
//! the host is an object opened from the JSON its description gives. Runs the addon at argv[1]
//! with the descriptor at argv[2], and invokes each request file after it, printing each response.
//! Built with `--features engine` and `EXT_ENGINE_LINK=ext_pledge=<libext_pledge_host_static.a>`,
//! or given the shared library at run time in EXT_PLEDGE_LIBRARY.
use ext_io::engine::{Handlers, Library};
use std::{fs, path::Path, sync::Arc};

fn pledge() -> Result<Arc<Library>, Box<dyn std::error::Error>> {
    Ok(match std::env::var_os("EXT_PLEDGE_LIBRARY") {
        Some(path) => Library::load("ext_pledge", Path::new(&path))?,
        None => Library::open("ext_pledge")?,
    })
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 4 {
        return Err("expected guest descriptor request files".into());
    }
    let executable = serde_json::Value::from(args[1].as_str());
    let descriptor = fs::read_to_string(&args[2])?;
    // Fixture policy only: an application verifies the addon's provenance and authorizes each
    // operation in the verify and authorize handlers.
    let config = format!(
        r#"{{"descriptor":{descriptor},"backend":{{"kind":"process","executable":{executable}}},"verify":"event","authorize":"event"}}"#
    );
    let handlers = Handlers::new()
        .on("verify", |_| Ok(Vec::new()))
        .on("authorize", |_| Ok(Vec::new()));
    let host = pledge()?.open_object("host", config.as_bytes(), handlers)?;
    host.call("start", b"")?;
    for file in &args[3..] {
        let request = fs::read_to_string(file)?;
        let response = host.call("invoke", format!(r#"{{"request":{request}}}"#).as_bytes())?;
        println!("{}", String::from_utf8(response)?);
    }
    host.call("drain", b"")?;
    Ok(())
}
