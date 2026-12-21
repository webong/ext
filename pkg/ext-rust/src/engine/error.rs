//! Errors, by the name every library of the engine gives its codes.

use std::fmt;

/// A failed operation. Every library of the engine names its codes in one vocabulary ("invalid",
/// "not_found", "canceled", ...), though the numbers differ between libraries, so an error is
/// matched by its name: `err == Error::CANCELED` holds for any library's "canceled". `code` is the
/// library's own number, or -1 for a failure the engine binding found itself (an operation the
/// description does not list, an object already closed, a library that is not linked).
#[derive(Debug, Clone, Copy)]
pub struct Error {
    pub code: i32,
    pub name: &'static str,
}

impl Error {
    pub const INVALID: Error = Error::own("invalid");
    pub const DENIED: Error = Error::own("denied");
    pub const NOT_FOUND: Error = Error::own("not_found");
    pub const UNSUPPORTED: Error = Error::own("unsupported");
    pub const CLOSED: Error = Error::own("closed");
    pub const TIMEOUT: Error = Error::own("timeout");
    pub const CANCELED: Error = Error::own("canceled");
    pub const EXISTS: Error = Error::own("exists");
    pub const MISMATCH: Error = Error::own("mismatch");
    pub const SEQUENCE: Error = Error::own("sequence");
    pub const PROTOCOL: Error = Error::own("protocol");
    pub const EXPIRED: Error = Error::own("expired");
    pub const MISSING: Error = Error::own("missing");
    pub const BUSY: Error = Error::own("busy");
    pub const IO: Error = Error::own("io");

    /// A failure the binding found itself, named in the shared vocabulary.
    pub const fn own(name: &'static str) -> Error {
        Error { code: -1, name }
    }

    /// Whether this is the error the vocabulary calls `name`.
    pub fn is(&self, name: &str) -> bool {
        self.name == name
    }
}

impl PartialEq for Error {
    fn eq(&self, other: &Self) -> bool {
        self.name == other.name
    }
}
impl Eq for Error {}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.name)
    }
}

impl std::error::Error for Error {}
