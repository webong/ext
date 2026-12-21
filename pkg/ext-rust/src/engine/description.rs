//! A library's description of its own interface: the answer of `describe` on handle 0
//! (`lib/<library>/interface.json`). The engine binding is driven by it: which objects there are,
//! which operations each serves and what their inputs take, which events each raises and how each
//! is answered. Schemas are kept as JSON values for a caller or generator that wants them.

use serde::Deserialize;
use serde_json::Value;
use std::collections::HashMap;

/// A library's description of its interface.
#[derive(Debug, Clone, Deserialize)]
pub struct Description {
    /// The prefix of the library's functions (`ext_pledge` for `ext_pledge_open`, ...).
    pub library: String,
    pub abi_version: u32,
    #[serde(default)]
    pub about: String,
    /// The library's codes by number, in the shared vocabulary.
    #[serde(default)]
    pub codes: Vec<String>,
    /// The kinds of object; the one called "library" is handle 0, never opened or closed.
    pub objects: HashMap<String, ObjectDescription>,
}

/// One kind of object.
#[derive(Debug, Clone, Default, Deserialize)]
pub struct ObjectDescription {
    #[serde(default)]
    pub about: String,
    /// The JSON Schema of its config.
    #[serde(default)]
    pub config: Value,
    #[serde(default)]
    pub operations: HashMap<String, OperationDescription>,
    #[serde(default)]
    pub events: HashMap<String, EventDescription>,
}

/// One operation.
#[derive(Debug, Clone, Default, Deserialize)]
pub struct OperationDescription {
    #[serde(default)]
    pub about: String,
    /// The JSON Schemas of its input and output.
    #[serde(default)]
    pub input: Value,
    #[serde(default)]
    pub output: Value,
    /// The events it raises for the call itself, which carry the call's tag.
    #[serde(default)]
    pub raises: Vec<String>,
}

/// One kind of event and how it is answered.
#[derive(Debug, Clone, Default, Deserialize)]
pub struct EventDescription {
    #[serde(default)]
    pub about: String,
    /// "allow" (a policy: allowed or not), "result" (a payload or a public error) or "none".
    #[serde(default)]
    pub answer: String,
    /// Whether it belongs to the call whose tag it carries.
    #[serde(default)]
    pub call: bool,
    #[serde(default)]
    pub data: Value,
    /// The public error a "result" event is answered with when its handler fails privately.
    #[serde(default)]
    pub default_error: Option<Value>,
}

impl OperationDescription {
    /// Whether the operation's input has the member `name` (`tag`, `timeout_ms`).
    pub fn takes(&self, name: &str) -> bool {
        self.input
            .get("properties")
            .and_then(|p| p.get(name))
            .is_some()
    }
}

impl ObjectDescription {
    /// Whether the object serves `operation`.
    pub fn serves(&self, operation: &str) -> bool {
        self.operations.contains_key(operation)
    }

    /// Whether its operations are submitted and their results taken later: the async model.
    pub fn is_async(&self) -> bool {
        ["submit", "results", "cancel"]
            .iter()
            .all(|op| self.serves(op))
    }
}

impl EventDescription {
    /// The public error a failed "result" handler answers with.
    pub(crate) fn failure(&self) -> String {
        self.default_error.as_ref().map_or_else(
            || r#"{"code":"failed","message":"the handler failed"}"#.to_owned(),
            Value::to_string,
        )
    }
}
