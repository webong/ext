//! The engine's pure services and package digests.
#[cfg(feature = "pledge")]
use crate::pledge::check;
use crate::pledge::{cstring, ffi, output, Error};
/// Run a pure bounded JSON engine service; see lib/pledge/services.md.
pub fn service(operation: &str, input: &[u8]) -> Result<Vec<u8>, Error> {
    let name = cstring(operation)?;
    output(|out| unsafe {
        ffi::ext_pledge_services_call(name.as_ptr(), input.as_ptr(), input.len(), out)
    })
}
pub fn sha256(input: &[u8]) -> [u8; 32] {
    let mut out = [0; 32];
    unsafe {
        ffi::ext_pledge_sha256(input.as_ptr(), input.len(), out.as_mut_ptr());
    }
    out
}
#[cfg(feature = "pledge")]
pub fn verify_artifacts(manifest: &[u8], root: &str) -> Result<(), Error> {
    let root = cstring(root)?;
    check(unsafe {
        ffi::ext_pledge_package_verify(manifest.as_ptr(), manifest.len(), root.as_ptr())
    })
}
#[cfg(feature = "pledge")]
pub fn directory_digest(root: &str) -> Result<[u8; 32], Error> {
    let root = cstring(root)?;
    let mut out = [0; 32];
    check(unsafe { ffi::ext_pledge_directory_digest(root.as_ptr(), out.as_mut_ptr()) })?;
    Ok(out)
}
#[cfg(test)]
mod tests {
    use super::*;
    const DESCRIPTOR: &[u8] = include_bytes!("../../../../lib/pledge/testdata/v1/descriptor.json");
    #[test]
    fn services() {
        assert!(service("descriptor.validate", DESCRIPTOR).is_ok());
        assert_eq!(
            sha256(b"abc"),
            [
                0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae,
                0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61,
                0xf2, 0x00, 0x15, 0xad
            ]
        );
        assert_eq!(service("unknown", b"{}"), Err(Error(4)));
    }
}
