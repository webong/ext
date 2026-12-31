//! Authoring an addon's guest side: typed operations, the serve loop over JSON lines, frames
//! (progress and reverse calls) and the C ABI export. Domain policy is mandatory. Hosts are the
//! engine's: see `ext-pledge`.
pub mod cabi;
pub mod capability;
pub mod event_streams;
pub mod frames;
pub mod guest;
pub mod serve;
pub mod wire;
pub use cabi::export_guest;
pub use event_streams::{EventStream, EventStreamOptions, EventStreams, StreamError, WorkResult};
pub use guest::{CallContext, Guest, Method, Registry};
pub use serve::{serve, serve_stdio, serve_with, Mode, Reverse};
pub use wire::{
    ContractRef, Descriptor, Identity, Operation, ProgressLimits, RemoteError, Request,
};
pub const VERSION: &str = "ext.io.pc/v1";
pub const MAX_FRAME: usize = 24 << 20;
pub const DEFAULT_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(30);
#[derive(Debug)]
pub enum Error {
    Invalid,
    Denied,
    Mismatch,
    Unsupported,
    Closed,
    Deadline,
    Transport,
    /// The peer broke the framing rules: a frame that is not valid, or one the
    /// connection did not allow. The session is over.
    Protocol,
    Remote(RemoteError),
}
impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{self:?}")
    }
}
impl std::error::Error for Error {}
pub type Result<T> = std::result::Result<T, Error>;
pub type Policy = std::sync::Arc<dyn Fn(&Request) -> Result<()> + Send + Sync>;
