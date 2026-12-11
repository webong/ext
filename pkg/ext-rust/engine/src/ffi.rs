//! Raw embedding ABI v2. Pointers, callbacks, threads and ownership follow the
//! installed ext_plugin_host.h, ext_plugin_author.h, ext_plugin_instance.h and ext_plugin_stream.h headers.
#![allow(non_camel_case_types)]
use std::ffi::{c_char, c_void};
pub type Status = i32;
#[repr(C)]
pub struct Buffer {
    pub data: *mut u8,
    pub len: usize,
}
#[repr(C)]
pub struct Call {
    pub struct_size: u32,
    pub timeout_ms: u32,
    pub cancel: *const c_void,
    pub value: *mut c_void,
}
pub type Policy = unsafe extern "C" fn(*mut c_void, *const u8, usize) -> i32;
pub type Emit = unsafe extern "C" fn(*mut c_void, *const u8, usize) -> Status;
#[repr(C)]
pub struct HostOptions {
    pub abi_version: u32,
    pub struct_size: u32,
    pub descriptor: *const u8,
    pub descriptor_len: usize,
    pub verify: Policy,
    pub authorize: Policy,
    pub user: *mut c_void,
}
#[repr(C)]
pub struct Backend {
    pub struct_size: u32,
    pub kind: u32,
    pub config: *const c_void,
    pub config_size: usize,
}
#[repr(C)]
pub struct Process {
    pub struct_size: u32,
    pub executable: *const c_char,
    pub arguments: *const *const c_char,
    pub argument_count: usize,
    pub environment: *const *const c_char,
    pub environment_count: usize,
}
pub type ContextPolicy = unsafe extern "C" fn(*mut c_void, *const Call, *const u8, usize) -> i32;
pub type Observer = unsafe extern "C" fn(*mut c_void, *const Call, *const u8, usize);
#[repr(C)]
pub struct Hooks {
    pub struct_size: u32,
    pub user: *mut c_void,
    pub verify: Option<ContextPolicy>,
    pub authorize: Option<ContextPolicy>,
    pub observe: Option<Observer>,
}
#[repr(C)]
pub struct Extension {
    pub struct_size: u32,
    pub flags: u32,
    pub user: *mut c_void,
    pub connect: unsafe extern "C" fn(*mut c_void, *const Call, Emit, *mut c_void) -> Status,
    pub invoke: unsafe extern "C" fn(
        *mut c_void,
        *const u8,
        usize,
        *const Call,
        Emit,
        *mut c_void,
    ) -> Status,
    pub close: unsafe extern "C" fn(*mut c_void),
    pub release: unsafe extern "C" fn(*mut c_void),
}
#[repr(C)]
pub struct StoreLayout {
    pub manifest_path: *const std::ffi::c_char,
    pub fallback_path: *const std::ffi::c_char,
}

/// Bounds on one package store (`ext_plugin_store_limits`); zero takes the default.
#[repr(C)]
pub struct StoreLimits {
    pub max_artifact_bytes: u64,
    pub max_tree_files: u32,
    pub max_tree_bytes: u64,
}
/// Keep the execute bit of a file artifact that has one in the source.
pub const STORE_PRESERVE_EXECUTABLE: u32 = 1;
/// Progress events of a call: `deliver` receives the JSON of one event.
#[repr(C)]
pub struct ProgressOptions {
    pub struct_size: u32,
    pub deliver: Option<unsafe extern "C" fn(*mut c_void, *const u8, usize)>,
    pub user: *mut c_void,
    pub events_per_second: u32,
    pub bytes_per_second: u32,
}
pub type ReverseEmit = unsafe extern "C" fn(*mut c_void, u32, *const u8, usize) -> Status;
pub type ReverseHandler = unsafe extern "C" fn(
    *mut c_void,
    *const Call,
    *const u8,
    usize,
    ReverseEmit,
    *mut c_void,
) -> Status;
/// The services a host offers its plugin (`ext_plugin_host_set_services`).
#[repr(C)]
pub struct Services {
    pub struct_size: u32,
    pub user: *mut c_void,
    pub authorize: ContextPolicy,
    /// NULL only for `ext_plugin_registry_attach`, where the registry is the handler.
    pub handle: Option<ReverseHandler>,
    pub timeout_ms: u32,
    pub max_payload_bytes: u32,
    pub max_in_flight: u32,
    pub session_value: *mut c_void,
}
/// One edge of a guest registry (`ext_plugin_registry_route`).
#[repr(C)]
pub struct RegistryEdge {
    pub struct_size: u32,
    pub from_name: *const c_char,
    pub from_version: *const c_char,
    pub from_operation: *const c_char,
    pub to_name: *const c_char,
    pub to_version: *const c_char,
    pub to_operation: *const c_char,
}
pub type GuestEmit = unsafe extern "C" fn(*mut c_void, u32, *const u8, usize) -> Status;
#[repr(C)]
pub struct GuestOptions {
    pub abi_version: u32,
    pub struct_size: u32,
    pub descriptor: *const u8,
    pub descriptor_len: usize,
    pub max_call_ms: u32,
    pub user: *mut c_void,
    pub handle: unsafe extern "C" fn(
        *mut c_void,
        *mut c_void,
        *const u8,
        usize,
        u32,
        GuestEmit,
        *mut c_void,
    ) -> Status,
}
#[repr(C)]
pub struct InstanceOptions {
    pub struct_size: u32,
    pub capacity: u32,
    pub user: *mut c_void,
    pub validate: unsafe extern "C" fn(*mut c_void, *const u8, usize) -> Status,
    pub create: unsafe extern "C" fn(
        *mut c_void,
        *const Call,
        *const c_void,
        *const u8,
        usize,
        *const u8,
        usize,
        *mut *mut c_void,
    ) -> Status,
    pub dispose: unsafe extern "C" fn(*mut c_void, *mut c_void) -> Status,
    pub observe: Option<
        unsafe extern "C" fn(*mut c_void, *const u8, usize, *const u8, usize, *const c_char),
    >,
}
#[repr(C)]
pub struct StreamOptions {
    pub struct_size: u32,
    pub capacity: u32,
    pub max_age_ms: u32,
    pub user: *mut c_void,
    pub open: unsafe extern "C" fn(
        *mut c_void,
        *const Call,
        *const c_void,
        *const u8,
        usize,
        *mut *mut c_void,
    ) -> Status,
    pub read: unsafe extern "C" fn(
        *mut c_void,
        *mut c_void,
        *const Call,
        *const c_void,
        u32,
        Emit,
        *mut c_void,
    ) -> Status,
    pub close: unsafe extern "C" fn(*mut c_void, *mut c_void) -> Status,
    pub release: unsafe extern "C" fn(*mut c_void, *mut c_void),
}
extern "C" {
    pub fn ext_plugin_open(config: *const c_char, len: usize, handle: *mut u64) -> Status;
    pub fn ext_plugin_call(
        handle: u64,
        operation: *const c_char,
        input: *const c_char,
        len: usize,
        output: *mut *mut c_char,
        output_len: *mut usize,
    ) -> Status;
    pub fn ext_plugin_close(handle: u64) -> Status;
    pub fn ext_plugin_free(output: *mut c_void);
    pub fn ext_plugin_code_name(status: Status) -> *const c_char;
    pub fn ext_plugin_host_abi_version() -> u32;
    pub fn ext_plugin_host_create(
        o: *const HostOptions,
        b: *const Backend,
        out: *mut *mut c_void,
    ) -> Status;
    pub fn ext_plugin_host_set_hooks(h: *mut c_void, o: *const Hooks) -> Status;
    pub fn ext_plugin_host_start_with_options(h: *mut c_void, o: *const Call) -> Status;
    pub fn ext_plugin_host_invoke_with_options(
        h: *mut c_void,
        p: *const u8,
        n: usize,
        o: *const Call,
        out: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_host_call(
        h: *mut c_void,
        p: *const u8,
        n: usize,
        o: *const Call,
        out: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_host_call_progress(
        h: *mut c_void,
        p: *const u8,
        n: usize,
        o: *const Call,
        progress: *const ProgressOptions,
        out: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_host_set_services(h: *mut c_void, s: *const Services) -> Status;
    pub fn ext_plugin_registry_create(out: *mut *mut c_void) -> Status;
    pub fn ext_plugin_registry_register(
        r: *mut c_void,
        name: *const c_char,
        version: *const c_char,
        h: *mut c_void,
    ) -> Status;
    pub fn ext_plugin_registry_unregister(
        r: *mut c_void,
        name: *const c_char,
        version: *const c_char,
    ) -> Status;
    pub fn ext_plugin_registry_route(r: *mut c_void, e: *const RegistryEdge) -> Status;
    pub fn ext_plugin_registry_attach(r: *mut c_void, h: *mut c_void, s: *const Services)
        -> Status;
    pub fn ext_plugin_registry_destroy(r: *mut c_void);
    pub fn ext_plugin_host_drain_with_options(h: *mut c_void, o: *const Call) -> Status;
    pub fn ext_plugin_host_get_state(h: *mut c_void) -> i32;
    pub fn ext_plugin_host_close(h: *mut c_void);
    pub fn ext_plugin_host_destroy(h: *mut c_void);
    pub fn ext_plugin_host_status_string(s: Status) -> *const c_char;
    pub fn ext_plugin_host_validate_json(p: *const u8, n: usize) -> Status;
    pub fn ext_plugin_buffer_free(b: *mut Buffer);
    pub fn ext_plugin_cancel_create(out: *mut *mut c_void) -> Status;
    pub fn ext_plugin_cancel_signal(c: *mut c_void);
    pub fn ext_plugin_cancel_is_signaled(c: *const c_void) -> i32;
    pub fn ext_plugin_cancel_destroy(c: *mut c_void);
    pub fn ext_plugin_services_call(
        op: *const c_char,
        p: *const u8,
        n: usize,
        out: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_sha256(p: *const u8, n: usize, out: *mut u8) -> Status;
    pub fn ext_plugin_package_verify(p: *const u8, n: usize, root: *const c_char) -> Status;
    pub fn ext_plugin_directory_digest(root: *const c_char, out: *mut u8) -> Status;
    pub fn ext_plugin_store_open_with_layout(
        root: *const std::ffi::c_char,
        limits: *const StoreLimits,
        layout: *const StoreLayout,
        out: *mut *mut c_void,
    ) -> i32;
    pub fn ext_plugin_store_open(
        root: *const c_char,
        limits: *const StoreLimits,
        out: *mut *mut c_void,
    ) -> Status;
    pub fn ext_plugin_store_close(s: *mut c_void);
    pub fn ext_plugin_store_install(
        s: *mut c_void,
        source: *const c_char,
        flags: u32,
        manifest: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_store_upgrade(
        s: *mut c_void,
        source: *const c_char,
        flags: u32,
        manifest: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_store_replace(
        s: *mut c_void,
        source: *const c_char,
        flags: u32,
        manifest: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_store_remove(s: *mut c_void, id: *const c_char) -> Status;
    pub fn ext_plugin_store_install_archive(
        s: *mut c_void,
        archive: *const c_char,
        sha256: *const c_char,
        id: *const c_char,
        flags: u32,
        max_archive_bytes: u64,
        manifest: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_store_receipt(
        s: *mut c_void,
        id: *const c_char,
        receipt: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_store_load(
        s: *mut c_void,
        id: *const c_char,
        manifest: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_store_ids(s: *mut c_void, ids: *mut Buffer) -> Status;
    pub fn ext_plugin_store_list(s: *mut c_void, packages: *mut Buffer) -> Status;
    pub fn ext_plugin_store_verify(s: *mut c_void, checks: *mut Buffer) -> Status;
    pub fn ext_plugin_store_list_unverified(s: *mut c_void, listing: *mut Buffer) -> Status;
    pub fn ext_plugin_store_resolve_entrypoint(
        s: *mut c_void,
        id: *const c_char,
        contract: *const c_char,
        version: *const c_char,
        protocol: *const c_char,
        reviewed_digest: *const c_char,
        os: *const c_char,
        arch: *const c_char,
        entrypoint: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_layered_open(
        roots: *const *const c_char,
        count: usize,
        limits: *const StoreLimits,
        out: *mut *mut c_void,
    ) -> Status;
    pub fn ext_plugin_layered_open_with_layout(
        roots: *const *const c_char,
        count: usize,
        limits: *const StoreLimits,
        layout: *const StoreLayout,
        out: *mut *mut c_void,
    ) -> Status;
    pub fn ext_plugin_layered_close(l: *mut c_void);
    pub fn ext_plugin_layered_load(
        l: *mut c_void,
        id: *const c_char,
        manifest: *mut Buffer,
        layer: *mut usize,
    ) -> Status;
    pub fn ext_plugin_layered_list(l: *mut c_void, packages: *mut Buffer) -> Status;
    pub fn ext_plugin_layered_verify(l: *mut c_void, checks: *mut Buffer) -> Status;
    pub fn ext_plugin_layered_list_unverified(l: *mut c_void, listing: *mut Buffer) -> Status;
    pub fn ext_plugin_guest_create(o: *const GuestOptions, out: *mut *mut c_void) -> Status;
    pub fn ext_plugin_guest_descriptor(g: *mut c_void, out: *mut Buffer) -> Status;
    pub fn ext_plugin_guest_invoke(
        g: *mut c_void,
        p: *const u8,
        n: usize,
        ms: u32,
        user: *mut c_void,
        out: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_guest_destroy(g: *mut c_void);
    pub fn ext_plugin_instances_create(o: *const InstanceOptions, out: *mut *mut c_void) -> Status;
    pub fn ext_plugin_instances_configure(
        m: *mut c_void,
        key: *const u8,
        kn: usize,
        revision: *const u8,
        rn: usize,
        config: *const u8,
        cn: usize,
        o: *const Call,
    ) -> Status;
    pub fn ext_plugin_instances_acquire(
        m: *mut c_void,
        key: *const u8,
        n: usize,
        out: *mut *mut c_void,
    ) -> Status;
    pub fn ext_plugin_lease_value(l: *const c_void) -> *mut c_void;
    pub fn ext_plugin_lease_revision(l: *const c_void, n: *mut usize) -> *const u8;
    pub fn ext_plugin_lease_release(l: *mut c_void) -> Status;
    pub fn ext_plugin_instances_remove(m: *mut c_void, key: *const u8, n: usize) -> Status;
    pub fn ext_plugin_instances_close(m: *mut c_void, o: *const Call) -> Status;
    pub fn ext_plugin_instances_destroy(m: *mut c_void) -> Status;
    pub fn ext_plugin_streams_create(o: *const StreamOptions, out: *mut *mut c_void) -> Status;
    pub fn ext_plugin_streams_open(
        s: *mut c_void,
        scope: *const u8,
        sn: usize,
        p: *const u8,
        n: usize,
        o: *const Call,
        out: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_streams_read(
        s: *mut c_void,
        scope: *const u8,
        sn: usize,
        id: *const c_char,
        sequence: u64,
        limit: u32,
        o: *const Call,
        out: *mut Buffer,
    ) -> Status;
    pub fn ext_plugin_streams_remove(
        s: *mut c_void,
        scope: *const u8,
        sn: usize,
        id: *const c_char,
    ) -> Status;
    pub fn ext_plugin_streams_close(s: *mut c_void) -> Status;
    pub fn ext_plugin_streams_destroy(s: *mut c_void) -> Status;
}
