//! The package store of `lib/pledge` as an engine object, held to the archive fixtures every store
//! runs in every language: lib/pledge/testdata/v1/archive-cases.json with the archives beside it.
mod common;
use common::{json, library, repository, Scratch};
use ext_io::engine::Error;
use serde_json::{json, Value};
use std::fs;

fn text<'a>(value: &'a Value, key: &str) -> Option<&'a str> {
    value.get(key).and_then(Value::as_str)
}

fn status(result: &Result<Vec<u8>, Error>) -> &'static str {
    match result {
        Ok(_) => "ok",
        Err(e)
            if ["exists", "not_found", "mismatch", "unsupported", "invalid"].contains(&e.name) =>
        {
            e.name
        }
        Err(_) => "failed",
    }
}

#[test]
fn archive_cases() {
    let Some(pledge) = library("ext_pledge") else {
        return;
    };
    let Some(path) = repository("lib/pledge/testdata/v1/archive-cases.json") else {
        return;
    };
    let dir = path.parent().unwrap().to_owned();
    let fixture = json(&fs::read(&path).unwrap());
    let cases = fixture["cases"].as_array().unwrap();
    assert!(!cases.is_empty(), "no cases");
    for case in cases {
        let name = text(case, "name").unwrap();
        let limit = |key: &str| {
            case.pointer(&format!("/limits/{key}"))
                .and_then(Value::as_u64)
                .unwrap_or(0)
        };
        let scratch = Scratch::new("archive");
        let root = scratch.0.join("plugins");
        let config = json!({
            "root": root,
            "limits": {
                "max_artifact_bytes": limit("maxArtifactBytes"),
                "max_tree_files": limit("maxTreeFiles"),
                "max_tree_bytes": limit("maxTreeBytes"),
            },
        });
        let store = pledge
            .open_raw("store", config.to_string().as_bytes())
            .unwrap();
        for (i, step) in case["steps"].as_array().unwrap().iter().enumerate() {
            let sha256 = text(step, "sha256");
            let mut got_revision = String::new();
            let got = if let Some(archive) = text(step, "install") {
                let mut input =
                    json!({"archive": dir.join(archive), "sha256": sha256.unwrap_or("")});
                if let Some(id) = text(step, "id") {
                    input["id"] = id.into();
                }
                if limit("maxArchiveBytes") > 0 {
                    input["max_archive_bytes"] = limit("maxArchiveBytes").into();
                }
                let result = store.call("install_archive", input.to_string().as_bytes());
                if let Ok(manifest) = &result {
                    got_revision = json(manifest)["identity"]["revision"]
                        .as_str()
                        .unwrap()
                        .to_owned();
                }
                status(&result)
            } else if let Some(id) = text(step, "receipt") {
                let result = store.call("receipt", json!({"id": id}).to_string().as_bytes());
                if let Ok(receipt) = &result {
                    let receipt = json(receipt);
                    assert_eq!(text(&receipt, "id"), Some(id), "{name} step {i}");
                    assert_eq!(
                        text(&receipt, "artifact_sha256"),
                        sha256,
                        "{name} step {i}: receipt names another archive"
                    );
                    got_revision = text(&receipt, "revision").unwrap().to_owned();
                }
                status(&result)
            } else if let Some(id) = text(step, "remove") {
                status(&store.call("remove", json!({"id": id}).to_string().as_bytes()))
            } else if let Some(id) = text(step, "damage") {
                let path = root
                    .join(id.replace('/', "%2f"))
                    .join(text(step, "path").unwrap());
                fs::write(path, "damaged").unwrap();
                "ok"
            } else {
                panic!("{name} step {i}: nothing to do");
            };
            let want = (
                text(step, "status").unwrap_or("ok"),
                text(step, "revision").unwrap_or(""),
            );
            assert_eq!((got, got_revision.as_str()), want, "{name} step {i}");
        }
        // Whatever happened, nothing is left under the root but packages and receipts.
        if let Ok(entries) = fs::read_dir(&root) {
            for entry in entries {
                let entry = entry.unwrap().file_name();
                let entry = entry.to_string_lossy();
                assert!(
                    !entry.starts_with('.') || entry == ".receipts",
                    "{name}: left {entry} in the store"
                );
            }
        }
        assert!(
            fs::symlink_metadata("/tmp/ext-archive-escape").is_err(),
            "{name}: an archive wrote outside the store"
        );
    }
}
