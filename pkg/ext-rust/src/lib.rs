//! ext for Rust: one crate with a module per area, each behind a Cargo feature of the same name.
//! A build that enables one area compiles none of another area's code or dependencies.
//!
//! - `addon` (default): authoring what runs on ext, an `ext.io.pc/v1` guest in pure Rust: typed
//!   operations, the serve loop, frames and the C ABI export. Needs no C library.
//! - `pledge`: the binding of the engine's `lib/pledge` (hosts, the guest registry, the package
//!   store, live peers, the services); `pledge-guest` is its guest core alone. Links the C library.
//!
//! The engine's other libraries, `lib/ledger` and `lib/agenda`, get a module of their own when a
//! Rust caller needs them.
#[cfg(feature = "addon")]
pub mod addon;
#[cfg(feature = "pledge-guest")]
pub mod pledge;
