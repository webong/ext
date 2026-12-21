//! ext for Rust: one crate with a module per area, each behind a Cargo feature of the same name.
//! A build that enables one area compiles none of another area's code or dependencies.
//!
//! - `addon` (default): authoring what runs on ext, an `ext.io.pc/v1` guest in pure Rust: typed
//!   operations, the serve loop, frames and the C ABI export. Needs no C library.
//! - `engine`: the engine's C libraries (`lib/pledge`, `lib/ledger`, `lib/agenda`, ...) through the
//!   one interface they share, driven by each library's description. It names no library: a Rust
//!   host, store or supervisor is an object of the library the caller chooses.
//! - `download`: an HTTPS download under the shared rules, for archives a store installs.
#[cfg(feature = "addon")]
pub mod addon;
#[cfg(feature = "download")]
pub mod download;
#[cfg(feature = "engine")]
pub mod engine;
