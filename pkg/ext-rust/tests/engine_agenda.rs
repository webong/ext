//! `lib/agenda` through the same engine API as every library, held to its shared checks
//! (lib/agenda/testdata/v1/cases.json): Agenda has only its library object (issue #320).
mod common;
use common::{json, library, repository};
use serde_json::Value;

/// Whether `want` is a subset of `got`.
fn within(want: &Value, got: &Value) -> bool {
    match (want, got) {
        (Value::Object(w), Value::Object(g)) => w
            .iter()
            .all(|(k, v)| g.get(k).is_some_and(|x| within(v, x))),
        _ => want == got,
    }
}

#[test]
fn the_agenda_checks() {
    let Some(agenda) = library("ext_agenda") else {
        return;
    };
    let Some(path) = repository("lib/agenda/testdata/v1/cases.json") else {
        return;
    };
    assert_eq!(agenda.description().objects.len(), 1);
    let fixture = json(&std::fs::read(path).unwrap());
    let mut failures = Vec::new();
    for check in fixture["checks"].as_array().unwrap() {
        let name = check["name"].as_str().unwrap();
        let input = match check.get("raw").and_then(Value::as_str) {
            Some(raw) => raw.as_bytes().to_vec(),
            None => check["input"].to_string().into_bytes(),
        };
        let result = agenda.call(check["operation"].as_str().unwrap(), &input);
        let ok = match (&result, check.get("code")) {
            (Err(e), Some(code)) => code == e.name,
            (Ok(out), None) => {
                let got = json(out);
                check.get("expect").is_none_or(|want| *want == got)
                    && check.get("reply").is_none_or(|want| within(want, &got))
            }
            _ => false,
        };
        if !ok {
            failures.push(format!(
                "{name}: {:?}",
                result.map(|o| String::from_utf8_lossy(&o).into_owned())
            ));
        }
    }
    assert!(failures.is_empty(), "{failures:#?}");
}
