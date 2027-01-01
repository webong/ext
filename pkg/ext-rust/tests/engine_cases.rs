//! `lib/ledger` and `lib/agenda` held to the cases every language's binding runs
//! (lib/<library>/testdata/binding/v1/cases.json); scripts/library-cases.sh runs them all.
mod common;
use common::{json, library, repository, Scratch};
use ext_io::engine::{Error, Library, Object};
use serde_json::{json, Value};
use std::{collections::HashMap, sync::Arc};

fn matches(want: &Value, got: &Value) -> bool {
    match (want, got) {
        (Value::Object(w), Value::Object(g)) => {
            (!w.is_empty() || g.is_empty())
                && w.iter()
                    .all(|(k, v)| g.get(k).is_some_and(|x| matches(v, x)))
        }
        (Value::Array(w), Value::Array(g)) => {
            w.len() == g.len() && w.iter().zip(g).all(|(w, g)| matches(w, g))
        }
        (Value::Number(w), Value::Number(g)) => w.as_f64() == g.as_f64(),
        _ => want == got,
    }
}

fn step(
    library: &Arc<Library>,
    objects: &mut HashMap<String, Object>,
    scratch: &Scratch,
    step: &Value,
) -> Result<Value, Error> {
    let members = |name: &str| step[name].as_object().cloned().unwrap_or_default();
    let mut input = members("input");
    for (member, name) in members("objects") {
        input.insert(member, json!(objects[name.as_str().unwrap()].handle()));
    }
    for (member, name) in members("paths") {
        input.insert(member, json!(scratch.0.join(name.as_str().unwrap())));
    }
    let input = Value::Object(input).to_string();
    if let Some(kind) = step["open"].as_str() {
        let opened = library.open_raw(kind, input.as_bytes())?;
        for name in members("objects").values() {
            opened.keep(&objects[name.as_str().unwrap()]);
        }
        objects.insert(step["as"].as_str().unwrap().to_owned(), opened);
        return Ok(Value::Null);
    }
    if let Some(name) = step["close"].as_str() {
        return objects[name].close().map(|()| Value::Null);
    }
    let operation = step["call"].as_str().unwrap();
    let out = match step["on"].as_str() {
        Some(name) => objects[name].call(operation, input.as_bytes())?,
        None => library.call(operation, input.as_bytes())?,
    };
    Ok(json(&out))
}

fn run(name: &str) {
    let Some(library) = library(name) else { return };
    let file = format!("lib/{}/testdata/binding/v1/cases.json", &name[4..]);
    let Some(path) = repository(&file) else {
        return;
    };
    for case in json(&std::fs::read(path).unwrap())["cases"]
        .as_array()
        .unwrap()
    {
        let scratch = Scratch::new("cases");
        let mut objects = HashMap::new();
        for s in case["steps"].as_array().unwrap() {
            let got = step(&library, &mut objects, &scratch, s);
            let ok = match (&got, s["code"].as_str()) {
                (Err(e), Some(code)) => e.name == code,
                (Ok(got), None) => s.get("expect").is_none_or(|want| matches(want, got)),
                _ => false,
            };
            assert!(ok, "{}: {s}\ngot {got:?}", case["name"]);
        }
    }
}

#[test]
fn the_ledger_cases() {
    run("ext_ledger");
}

#[test]
fn the_agenda_cases() {
    run("ext_agenda");
}
