//! Thin binding to the shared engine. FFI is generated from the C headers by
//! Zig's translate-c step. Handles and Buffer are owned and must not be copied;
//! call deinit exactly once after all concurrent uses have joined. No Go runtime.
const std = @import("std");
pub const ffi = @import("ffi");
/// Downloading an HTTPS archive for `Store.installArchive`.
pub const download = @import("download.zig");
/// Directory, server and client ownership for the described native live-peer object.
pub const Peer = @import("peer.zig").Peer;
pub const Error = error{ Invalid, Denied, Mismatch, Unsupported, Closed, Timeout, IO, OutOfMemory, Draining, NotFound, Ambiguous, Canceled, Updating, Capacity, Sequence, Protocol, Expired, Exists, Missing, UnknownStatus };
pub fn check(status: ffi.ext_pledge_status) Error!void {
    return switch (status) {
        ffi.EXT_PLEDGE_OK => {},
        ffi.EXT_PLEDGE_INVALID => error.Invalid,
        ffi.EXT_PLEDGE_DENIED => error.Denied,
        ffi.EXT_PLEDGE_MISMATCH => error.Mismatch,
        ffi.EXT_PLEDGE_UNSUPPORTED => error.Unsupported,
        ffi.EXT_PLEDGE_CLOSED => error.Closed,
        ffi.EXT_PLEDGE_TIMEOUT => error.Timeout,
        ffi.EXT_PLEDGE_IO => error.IO,
        ffi.EXT_PLEDGE_NOMEM => error.OutOfMemory,
        ffi.EXT_PLEDGE_DRAINING => error.Draining,
        ffi.EXT_PLEDGE_NOT_FOUND => error.NotFound,
        ffi.EXT_PLEDGE_AMBIGUOUS => error.Ambiguous,
        ffi.EXT_PLEDGE_CANCELED => error.Canceled,
        ffi.EXT_PLEDGE_UPDATING => error.Updating,
        ffi.EXT_PLEDGE_CAPACITY => error.Capacity,
        ffi.EXT_PLEDGE_SEQUENCE => error.Sequence,
        ffi.EXT_PLEDGE_PROTOCOL => error.Protocol,
        ffi.EXT_PLEDGE_EXPIRED => error.Expired,
        ffi.EXT_PLEDGE_EXISTS => error.Exists,
        ffi.EXT_PLEDGE_MISSING => error.Missing,
        else => error.UnknownStatus,
    };
}
pub const Buffer = struct {
    raw: ffi.ext_pledge_buffer = .{ .data = null, .len = 0 },
    pub fn bytes(self: *const Buffer) []const u8 {
        return if (self.raw.len == 0) &.{} else self.raw.data[0..self.raw.len];
    }
    pub fn deinit(self: *Buffer) void {
        ffi.ext_pledge_buffer_free(&self.raw);
    }
};
pub const Cancellation = struct {
    raw: ?*ffi.ext_pledge_cancel,
    pub fn init() Error!Cancellation {
        var c: ?*ffi.ext_pledge_cancel = null;
        try check(ffi.ext_pledge_cancel_create(&c));
        return .{ .raw = c };
    }
    pub fn signal(self: *const Cancellation) void {
        ffi.ext_pledge_cancel_signal(self.raw);
    }
    pub fn isSignaled(self: *const Cancellation) bool {
        return ffi.ext_pledge_cancel_is_signaled(self.raw) != 0;
    }
    pub fn deinit(self: *Cancellation) void {
        ffi.ext_pledge_cancel_destroy(self.raw);
        self.raw = null;
    }
};
pub const CallOptions = struct {
    timeout_ms: u32 = 30_000,
    cancel: ?*const Cancellation = null,
    value: ?*anyopaque = null,
    fn raw(self: CallOptions) ffi.ext_pledge_call_options {
        return .{ .struct_size = @sizeOf(ffi.ext_pledge_call_options), .timeout_ms = self.timeout_ms, .cancel = if (self.cancel) |c| c.raw else null, .value = self.value };
    }
};
pub const Process = struct { executable: [:0]const u8, arguments: []const [*:0]const u8 = &.{}, environment: []const [*:0]const u8 = &.{} };
pub const Policies = struct { verify: ffi.ext_pledge_policy, authorize: ffi.ext_pledge_policy, user: ?*anyopaque = null };
/// Progress events of one call. A zero rate uses the default (50 events and 65536
/// bytes of text per second, with a burst of twice that); the rate travels to the
/// plugin in the request, so both ends apply the same one. `deliver` receives the
/// JSON of one event on the calling thread, or on an engine thread when the plugin
/// declares reverse operations, and never after the call returns. It must be quick
/// and must not reenter the host; `user` must live until the call returns. A null
/// `deliver` limits and discards the events.
pub const Progress = struct {
    events_per_second: u32 = 0,
    bytes_per_second: u32 = 0,
    deliver: ffi.ext_pledge_progress_fn = null,
    user: ?*anyopaque = null,
    fn raw(self: Progress) ffi.ext_pledge_progress_options {
        return .{ .struct_size = @sizeOf(ffi.ext_pledge_progress_options), .deliver = self.deliver, .user = self.user, .events_per_second = self.events_per_second, .bytes_per_second = self.bytes_per_second };
    }
};
/// The services a host offers its plugin: the operations its descriptor lists under
/// `reverse`. The engine decides admission (declared, within bounds, before the
/// plugin's deadline, fewer than `max_in_flight`) and refuses with a stable code;
/// `authorize` and `handle` are the host's policy. They run on engine threads, up
/// to `max_in_flight` at a time, and receive the request as JSON and an
/// `ext_pledge_call_options` whose `cancel` is an engine-owned signal to poll. `handle`
/// emits exactly one result through `emit` (a payload, or a public error) and
/// returns `EXT_PLEDGE_OK`. Zero bounds use the defaults (30 s, 1 MiB, 4). `user` and
/// `session_value` must outlive the host.
pub const Services = struct {
    authorize: ffi.ext_pledge_context_policy,
    handle: ffi.ext_pledge_reverse_handler,
    user: ?*anyopaque = null,
    timeout_ms: u32 = 0,
    max_payload_bytes: u32 = 0,
    max_in_flight: u32 = 0,
    session_value: ?*anyopaque = null,
};
pub const Host = struct {
    raw: ?*ffi.ext_pledge_host,
    /// Callbacks and their user data must outlive Host. C snapshots strings and
    /// descriptor bytes. Policies must not reenter this same host.
    pub fn init(process: Process, descriptor: []const u8, policies: Policies) Error!Host {
        if (ffi.ext_pledge_host_abi_version() != ffi.EXT_PLEDGE_HOST_ABI_VERSION) return error.Mismatch;
        const p: ffi.ext_pledge_jsonline_process_config = .{ .struct_size = @sizeOf(ffi.ext_pledge_jsonline_process_config), .executable = process.executable.ptr, .arguments = @ptrCast(process.arguments.ptr), .argument_count = process.arguments.len, .environment = @ptrCast(process.environment.ptr), .environment_count = process.environment.len };
        const b: ffi.ext_pledge_backend_options = .{ .struct_size = @sizeOf(ffi.ext_pledge_backend_options), .kind = ffi.EXT_PLEDGE_BACKEND_JSONLINE_PROCESS_CONFIG, .config = &p, .config_size = @sizeOf(ffi.ext_pledge_jsonline_process_config) };
        const o: ffi.ext_pledge_host_options = .{ .abi_version = ffi.EXT_PLEDGE_HOST_ABI_VERSION, .struct_size = @sizeOf(ffi.ext_pledge_host_options), .descriptor = descriptor.ptr, .descriptor_len = descriptor.len, .verify = policies.verify, .authorize = policies.authorize, .user = policies.user };
        var host: ?*ffi.ext_pledge_host = null;
        try check(ffi.ext_pledge_host_create(&o, &b, &host));
        return .{ .raw = host };
    }
    pub fn start(self: *const Host, options: CallOptions) Error!void {
        var o = options.raw();
        try check(ffi.ext_pledge_host_start_with_options(self.raw, &o));
    }
    /// Install contextual policy/observer callbacks before start. The caller
    /// owns callback state until deinit; observers must be fast and nonblocking.
    pub fn setHooks(self: *const Host, hooks: ffi.ext_pledge_host_hooks) Error!void {
        var h = hooks;
        h.struct_size = @sizeOf(ffi.ext_pledge_host_hooks);
        try check(ffi.ext_pledge_host_set_hooks(self.raw, &h));
    }
    pub fn invoke(self: *const Host, request: []const u8, options: CallOptions) Error!Buffer {
        var o = options.raw();
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_host_invoke_with_options(self.raw, request.ptr, request.len, &o, &out.raw));
        return out;
    }
    pub fn call(self: *const Host, request: []const u8, options: CallOptions) Error!Buffer {
        var o = options.raw();
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_host_call(self.raw, request.ptr, request.len, &o, &out.raw));
        return out;
    }
    /// Offer reverse-call services to the plugin. Install before start.
    pub fn setServices(self: *const Host, services: Services) Error!void {
        const s: ffi.ext_pledge_host_services = .{ .struct_size = @sizeOf(ffi.ext_pledge_host_services), .user = services.user, .authorize = services.authorize, .handle = services.handle, .timeout_ms = services.timeout_ms, .max_payload_bytes = services.max_payload_bytes, .max_in_flight = services.max_in_flight, .session_value = services.session_value };
        try check(ffi.ext_pledge_host_set_services(self.raw, &s));
    }
    /// `call` for an operation that declares progress: the engine validates the
    /// events, applies the rate limit and delivers what passes before this returns,
    /// ending with a marker for any it dropped.
    pub fn callProgress(self: *const Host, request: []const u8, options: CallOptions, progress: Progress) Error!Buffer {
        var o = options.raw();
        var p = progress.raw();
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_host_call_progress(self.raw, request.ptr, request.len, &o, &p, &out.raw));
        return out;
    }
    /// Opens an event stream (`ext.stream/v2`) of the plugin with `parameters`, any JSON value. The host
    /// must be started, and outlive the stream. `error.Unsupported` when the plugin has none.
    pub fn openStream(self: *const Host, parameters: []const u8, options: EventStreamOptions) EventStreamError!EventStream {
        return EventStream.init(self, "{{\"parameters\":{s}}}", .{parameters}, options);
    }
    /// Reads on in a stream opened before, on this session or an earlier one if the stream outlives it.
    pub fn resumeStream(self: *const Host, at: EventStreamPosition, options: EventStreamOptions) EventStreamError!EventStream {
        for (at.id) |b| if (b < 0x20 or b == '"' or b == '\\') return error.Invalid;
        return EventStream.init(self, "{{\"id\":\"{s}\",\"after\":{d},\"input\":{d}}}", .{ at.id, at.after, at.input }, options);
    }
    pub fn drain(self: *const Host, options: CallOptions) Error!void {
        var o = options.raw();
        try check(ffi.ext_pledge_host_drain_with_options(self.raw, &o));
    }
    pub fn close(self: *const Host) void {
        ffi.ext_pledge_host_close(self.raw);
    }
    pub fn state(self: *const Host) ffi.ext_pledge_host_state {
        return ffi.ext_pledge_host_get_state(self.raw);
    }
    pub fn deinit(self: *Host) void {
        ffi.ext_pledge_host_destroy(self.raw);
        self.raw = null;
    }
};
/// JSON text an engine object answered. Owned: call deinit once.
pub const Text = struct {
    raw: [*c]u8 = null,
    len: usize = 0,
    pub fn bytes(self: *const Text) []const u8 {
        return if (self.len == 0) &.{} else self.raw[0..self.len];
    }
    pub fn deinit(self: *Text) void {
        ffi.ext_pledge_free(self.raw);
        self.* = .{};
    }
};
/// The time each call to the plugin has (at least 2000), and how long a read waits for the plugin's
/// signal before it asks again. Zero takes the defaults, 30000 and 5000. `refusal` receives what the
/// plugin said when opening fails with `error.Refused`, `{"error":{"code","message"}}`; deinit it then.
pub const EventStreamOptions = struct { call_timeout_ms: u32 = 0, poll_ms: u32 = 0, refusal: ?*Text = null };
/// `error.Refused`: the plugin answered `open` with an error of its own.
pub const EventStreamError = Error || error{Refused};
/// Where to read on: the stream's id, the last item kept, and the inputs sent (`EventStream.position`).
pub const EventStreamPosition = struct { id: []const u8, after: u64 = 0, input: u64 = 0 };
/// The host's side of one event stream. The engine holds the position, checks that no item is missing,
/// waits for the plugin's signals and repeats what was lost. Values go in and out as JSON. Several
/// threads may use it, such as one that reads and one that sends. Deinit it, with no call on it running,
/// before the host; the plugin keeps the stream, which `close` has it forget.
pub const EventStream = struct {
    handle: u64,
    fn init(host: *const Host, comptime format: []const u8, args: anytype, options: EventStreamOptions) EventStreamError!EventStream {
        const a = std.heap.c_allocator;
        const named = try std.fmt.allocPrint(a, format, args);
        defer a.free(named);
        const calls = if (options.call_timeout_ms == 0) 30_000 else options.call_timeout_ms;
        const poll = if (options.poll_ms == 0) 5_000 else options.poll_ms;
        const config = try std.fmt.allocPrint(a, "{s},\"call_timeout_ms\":{d},\"poll_ms\":{d}}}", .{ named[0 .. named.len - 1], calls, poll });
        defer a.free(config);
        var self: EventStream = .{ .handle = 0 };
        try check(ffi.ext_pledge_host_open_stream(host.raw, config.ptr, config.len, &self.handle));
        errdefer self.deinit();
        var started = try self.call("start", "{}");
        if (!std.mem.startsWith(u8, started.bytes(), "{\"error\":")) {
            started.deinit();
            return self;
        }
        if (options.refusal) |refusal| refusal.* = started else started.deinit();
        return error.Refused;
    }
    /// Waits up to `timeout_ms` for items after the last ones read: `{"items":[{"seq","value"}],"state"}`.
    /// `state` is `running`, `done`, `stopped` or `failed`, the last with `error`. After any failure the
    /// same read gets the same items. `error.NotFound`: the stream did not survive.
    pub fn read(self: *const EventStream, limits: struct { timeout_ms: u32 = 30_000, limit: u32 = 256 }) Error!Text {
        var input: [64]u8 = undefined;
        return self.call("read", std.fmt.bufPrint(&input, "{{\"timeout_ms\":{d},\"limit\":{d}}}", .{ limits.timeout_ms, limits.limit }) catch unreachable);
    }
    /// Says that every item up to `seq` is stored, so the plugin may forget them. A plugin that keeps as
    /// many as it may produces no more until then.
    pub fn ack(self: *const EventStream, seq: u64) Error!void {
        var input: [40]u8 = undefined;
        try self.run("ack", std.fmt.bufPrint(&input, "{{\"seq\":{d}}}", .{seq}) catch unreachable);
    }
    /// Sends one JSON value to the work. `error.Capacity`: its queue is full; `error.Sequence`: it has ended.
    pub fn send(self: *const EventStream, value: []const u8) Error!void {
        const input = try std.fmt.allocPrint(std.heap.c_allocator, "{{\"value\":{s}}}", .{value});
        defer std.heap.c_allocator.free(input);
        try self.run("send", input);
    }
    /// Asks the work to end. What it still produces is read as before.
    pub fn stop(self: *const EventStream) Error!void {
        try self.run("stop", "{}");
    }
    /// `{"id","lifetime","after","ack","input"}`: what `Host.resumeStream` takes. Keep the last item
    /// stored rather than `after`, the last one read.
    pub fn position(self: *const EventStream) Error!Text {
        return self.call("position", "{}");
    }
    /// Has the plugin forget the stream, stopping its work if it runs.
    pub fn close(self: *const EventStream) Error!void {
        try self.run("close", "{}");
    }
    pub fn deinit(self: *EventStream) void {
        _ = ffi.ext_pledge_close(self.handle);
        self.handle = 0;
    }
    /// Any operation of the engine's `stream` object, such as `submit` and `results` for an event loop.
    pub fn call(self: *const EventStream, operation: [:0]const u8, input: []const u8) Error!Text {
        var out: Text = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_call(self.handle, operation.ptr, input.ptr, input.len, @ptrCast(&out.raw), &out.len));
        return out;
    }
    fn run(self: *const EventStream, operation: [:0]const u8, input: []const u8) Error!void {
        var out = try self.call(operation, input);
        out.deinit();
    }
};
/// One end of a registry edge: a contract and an operation in it.
pub const RegistryEnd = struct { name: [:0]const u8, version: [:0]const u8, operation: [:0]const u8 };
/// The policy and bounds of a registry source (`Registry.attach`): as `Services`,
/// without `handle`, since the registry serves the calls.
pub const RegistrySource = struct {
    authorize: ffi.ext_pledge_context_policy,
    user: ?*anyopaque = null,
    timeout_ms: u32 = 0,
    max_payload_bytes: u32 = 0,
    max_in_flight: u32 = 0,
    session_value: ?*anyopaque = null,
};
/// A guest registry (`ext_registry_*` in ext_pledge_host.h): a reverse call one guest
/// makes is served by a forward call to another guest, along an edge declared
/// with `route`. An undeclared edge is refused with `reverse_undeclared`, an
/// unregistered target with `reverse_unavailable`, and a call that would re-enter
/// a host already on its call chain with `denied`; the target's answer passes
/// through unchanged. Hosts are borrowed, as in C: unregister a host's contracts
/// before its deinit (unregister waits for the calls routed to it), and deinit
/// the registry only after every host attached to it. Safe to use from several
/// threads.
pub const Registry = struct {
    raw: ?*ffi.ext_pledge_registry,
    pub fn init() Error!Registry {
        var raw: ?*ffi.ext_pledge_registry = null;
        try check(ffi.ext_pledge_registry_create(&raw));
        return .{ .raw = raw };
    }
    /// Names `host`, started and listing the contract, as the host that serves
    /// `name`/`version`. `error.Unsupported` when it does not list it,
    /// `error.Exists` when the contract is already registered.
    pub fn register(self: *const Registry, name: [:0]const u8, version: [:0]const u8, host: *const Host) Error!void {
        try check(ffi.ext_pledge_registry_register(self.raw, name.ptr, version.ptr, host.raw));
    }
    /// `error.NotFound` when the contract is not registered.
    pub fn unregister(self: *const Registry, name: [:0]const u8, version: [:0]const u8) Error!void {
        try check(ffi.ext_pledge_registry_unregister(self.raw, name.ptr, version.ptr));
    }
    /// A reverse call of `from` is served by a call of `to`. `error.Exists` when
    /// that reverse operation is already routed.
    pub fn route(self: *const Registry, from: RegistryEnd, to: RegistryEnd) Error!void {
        const e: ffi.ext_pledge_registry_edge = .{ .struct_size = @sizeOf(ffi.ext_pledge_registry_edge), .from_name = from.name.ptr, .from_version = from.version.ptr, .from_operation = from.operation.ptr, .to_name = to.name.ptr, .to_version = to.version.ptr, .to_operation = to.operation.ptr };
        try check(ffi.ext_pledge_registry_route(self.raw, &e));
    }
    /// Makes `host` a source, in place of `Host.setServices`. Install before start.
    pub fn attach(self: *const Registry, host: *const Host, source: RegistrySource) Error!void {
        const s: ffi.ext_pledge_host_services = .{ .struct_size = @sizeOf(ffi.ext_pledge_host_services), .user = source.user, .authorize = source.authorize, .handle = null, .timeout_ms = source.timeout_ms, .max_payload_bytes = source.max_payload_bytes, .max_in_flight = source.max_in_flight, .session_value = source.session_value };
        try check(ffi.ext_pledge_registry_attach(self.raw, host.raw, &s));
    }
    pub fn deinit(self: *Registry) void {
        ffi.ext_pledge_registry_destroy(self.raw);
        self.raw = null;
    }
};
pub const Guest = struct {
    raw: ?*ffi.ext_pledge_guest,
    /// Handler receives borrowed request bytes and an engine copying result sink.
    /// It must not retain those pointers or unwind across the C ABI.
    pub fn init(options: ffi.ext_pledge_guest_options) Error!Guest {
        var guest: ?*ffi.ext_pledge_guest = null;
        try check(ffi.ext_pledge_guest_create(&options, &guest));
        return .{ .raw = guest };
    }
    pub fn descriptor(self: *const Guest) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_guest_descriptor(self.raw, &out.raw));
        return out;
    }
    pub fn invoke(self: *const Guest, request: []const u8, timeout_ms: u32, context: ?*anyopaque) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_guest_invoke(self.raw, request.ptr, request.len, timeout_ms, context, &out.raw));
        return out;
    }
    pub fn deinit(self: *Guest) void {
        ffi.ext_pledge_guest_destroy(self.raw);
        self.raw = null;
    }
};
pub fn service(operation: [:0]const u8, input: []const u8) Error!Buffer {
    var out: Buffer = .{};
    errdefer out.deinit();
    try check(ffi.ext_pledge_services_call(operation.ptr, input.ptr, input.len, &out.raw));
    return out;
}
/// Bounds on a package store: one artifact file (a file inside a tree counts
/// too), the files in one tree and the bytes of one tree, and the archive file of
/// `Store.installArchive`. Zero takes the default: 4 GiB, 250000 files, 16 GiB and
/// 512 MiB.
pub const StoreLimits = struct { max_artifact_bytes: u64 = 0, max_tree_files: u32 = 0, max_tree_bytes: u64 = 0, max_archive_bytes: u64 = 0 };
/// Keep the execute bit of a file artifact that has one in the source.
/// Entrypoints and executable files in trees always keep it.
pub const StoreOptions = struct { preserve_executable: bool = false };
/// What `Store.resolveEntrypoint` is asked: the installed package, the contract and
/// protocol it must serve and the digest the caller reviewed. `os` and `arch` are
/// Go's GOOS and GOARCH names; null is the platform the engine was built for.
pub const EntrypointRequest = struct {
    id: [:0]const u8,
    contract: [:0]const u8,
    version: [:0]const u8,
    protocol: [:0]const u8,
    reviewed_digest: [:0]const u8,
    os: ?[:0]const u8 = null,
    arch: ?[:0]const u8 = null,
};
/// Owns EXT_HOME's cross-process package writer. Never copy this handle; serialize
/// access. Use `defer writer.deinit()` for cleanup and `close()` to observe release
/// failures. Contention is Exists; no stale-lock recovery is inferred.
pub const PackageWriter = struct {
    raw: ?*ffi.ext_pledge_store_writer,
    pub fn init(home: [:0]const u8) Error!PackageWriter {
        if (std.mem.indexOfScalar(u8, home, 0) != null) return error.Invalid;
        var raw: ?*ffi.ext_pledge_store_writer = null;
        try check(ffi.ext_pledge_store_writer_acquire(home.ptr, &raw));
        return .{ .raw = raw };
    }
    /// Consumes ownership even on mismatch; never deletes another writer's lock.
    pub fn close(self: *PackageWriter) Error!void {
        const raw = self.raw orelse return;
        self.raw = null;
        const status = ffi.ext_pledge_store_writer_release(raw);
        ffi.ext_pledge_store_writer_free(raw);
        try check(status);
    }
    pub fn deinit(self: *PackageWriter) void {
        self.close() catch {};
    }
};

/// The engine's package store: install, upgrade, replace, remove and load
/// reviewed `ext.io/v1` packages under a root the caller supplies, as the Go
/// store does. A missing root is an empty store, made by the first install. The
/// engine serializes calls on one store; several processes mutating one root are
/// coordinated by PackageWriter. Failures are statuses: `error.Invalid` for a
/// package, id or directory that is not valid or an artifact over a limit,
/// `error.Mismatch` for a digest that differs or an upgrade that changes the id
/// or the contracts, `error.Exists` for an install over an installed id and
/// `error.NotFound` for an id that is not installed. The buffers returned are
/// owned and freed with `deinit`.
pub const Store = struct {
    raw: ?*ffi.ext_pledge_store,
    max_archive_bytes: u64 = 0,
    pub fn init(root: [:0]const u8, limits: StoreLimits) Error!Store {
        return initWithManifest(root, limits, "plugin.json");
    }
    pub fn initWithManifest(root: [:0]const u8, limits: StoreLimits, manifest: [:0]const u8) Error!Store {
        const layout: ffi.ext_pledge_store_layout = .{ .manifest_path = manifest.ptr, .fallback_path = null };
        var raw: ?*ffi.ext_pledge_store = null;
        const c_limits: ffi.ext_pledge_store_limits = .{ .max_artifact_bytes = limits.max_artifact_bytes, .max_tree_files = limits.max_tree_files, .max_tree_bytes = limits.max_tree_bytes };
        try check(ffi.ext_pledge_store_open_with_layout(root.ptr, &c_limits, &layout, &raw));
        return .{ .raw = raw, .max_archive_bytes = limits.max_archive_bytes };
    }
    pub fn deinit(self: *Store) void {
        ffi.ext_pledge_store_close(self.raw);
        self.raw = null;
    }
    fn flags(options: StoreOptions) u32 {
        return if (options.preserve_executable) @as(u32, ffi.EXT_PLEDGE_STORE_PRESERVE_EXECUTABLE) else 0;
    }
    /// Copies the package in the directory `source`, never over an installed id,
    /// and returns the installed `plugin.json`, byte for byte as the source had it.
    pub fn install(self: *const Store, source: [:0]const u8, options: StoreOptions) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_store_install(self.raw, source.ptr, flags(options), &out.raw));
        return out;
    }
    /// Replaces an installed package with a new revision of the same id and
    /// contracts. The previous installation survives any failure.
    pub fn upgrade(self: *const Store, source: [:0]const u8, options: StoreOptions) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_store_upgrade(self.raw, source.ptr, flags(options), &out.raw));
        return out;
    }
    /// Installs or replaces the package of the source's id, whatever its contracts.
    pub fn replace(self: *const Store, source: [:0]const u8, options: StoreOptions) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_store_replace(self.raw, source.ptr, flags(options), &out.raw));
        return out;
    }
    /// Installs or upgrades the package in the local archive file `archive` (a
    /// zip, a gzip-compressed tar or a plain tar, told apart by content) after
    /// checking it against the pinned `sha256`, hexadecimal in either case. `id`,
    /// when not null, is the package the archive must hold. The archive is bounded
    /// by `StoreLimits.max_archive_bytes` and its extraction by the tree limits;
    /// only directories and regular files are extracted, and `plugin.json` is at
    /// the top or in the one top-level directory. Returns the installed
    /// `plugin.json`. A successful install leaves a receipt (see `receipt`); when
    /// the receipt names this digest and the installed revision, and the package
    /// still verifies, the archive is not opened. Besides the statuses of
    /// `install` and `upgrade`: `error.Mismatch` for a digest that differs, an
    /// archive of another id or other content at the installed revision;
    /// `error.Invalid` for a missing digest, an entry over a limit, a link, a
    /// special file, a path that is not safe on every platform or a zip64 archive;
    /// `error.Unsupported` for a format that is not read (zstd, xz, bzip2);
    /// `error.Missing` for an archive that is not there. Downloading is the
    /// application's, or `download.install`'s.
    pub fn installArchive(self: *const Store, archive: [:0]const u8, sha256_hex: [:0]const u8, id: ?[:0]const u8, options: StoreOptions) Error!Buffer {
        if (archive.len == 0 or std.mem.indexOf(u8, archive, "://") != null) return error.Invalid;
        var out: Buffer = .{};
        errdefer out.deinit();
        const want: [*c]const u8 = if (id) |name| name.ptr else null;
        try check(ffi.ext_pledge_store_install_archive(self.raw, archive.ptr, sha256_hex.ptr, want, flags(options), self.max_archive_bytes, &out.raw));
        return out;
    }
    /// The receipt an archive install left for `id`, as the JSON `{"id",
    /// "revision", "artifact_sha256"}` (the digest in lower case);
    /// `error.NotFound` when no archive install recorded one. It describes the
    /// install that wrote it: compare its revision with the installed package
    /// before relying on it. `remove` deletes it.
    pub fn receipt(self: *const Store, id: [:0]const u8) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_store_receipt(self.raw, id.ptr, &out.raw));
        return out;
    }
    /// Deletes one installed package and its receipt.
    pub fn remove(self: *const Store, id: [:0]const u8) Error!void {
        try check(ffi.ext_pledge_store_remove(self.raw, id.ptr));
    }
    /// Reads and verifies one installed package and returns its `plugin.json`.
    pub fn load(self: *const Store, id: [:0]const u8) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_store_load(self.raw, id.ptr, &out.raw));
        return out;
    }
    /// The installed ids as a JSON array of strings in byte order, without reading
    /// or verifying any package. Staging directories are skipped; any other entry
    /// that is not a package directory is `error.Invalid`.
    pub fn ids(self: *const Store) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_store_ids(self.raw, &out.raw));
        return out;
    }
    /// Reads and verifies every package and returns a JSON array of `{id,
    /// directory, layer, manifest}` sorted by id, the manifest being `plugin.json`
    /// as an embedded value. It fails with the status of the first entry that is
    /// not a package directory and of the first package that does not verify.
    pub fn list(self: *const Store) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_store_list(self.raw, &out.raw));
        return out;
    }
    /// Checks every entry without stopping at a bad one and returns a JSON array of
    /// `{id, directory, layer, status}`, where `status` is the engine status
    /// verifying it gave (0 for verified). It runs nothing and changes nothing.
    pub fn verify(self: *const Store) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_store_verify(self.raw, &out.raw));
        return out;
    }
    /// Reads only the manifests and checks them against their directory names; no
    /// artifact is read or hashed, so THE RESULT IS UNVERIFIED and must not be
    /// launched or trusted as it stands. Returns `{"packages": [...], "problems":
    /// [...]}` as JSON; a package that cannot be read does not hide the others.
    pub fn listUnverified(self: *const Store) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_store_list_unverified(self.raw, &out.raw));
        return out;
    }
    /// Chooses the entrypoint the installed package `request.id` offers for
    /// `request.protocol` on the requested platform, for a package the caller has
    /// reviewed, and returns the JSON `{"name","artifact","path","digest"}`: the
    /// entrypoint, its artifact, the artifact's path under the store and the package
    /// digest. The package is read and verified whole and must serve the exact
    /// contract and version (`error.Unsupported` otherwise, as when no entrypoint
    /// fits). It is chosen only when the package digest equals `reviewed_digest`
    /// (lowercase hex, as recorded at review): an empty or changed digest is
    /// `error.Denied`, so an installed package is never trusted for being installed.
    /// Nothing is run. The rules, including the score that picks between entrypoints,
    /// are in `ext_pledge_store_resolve_entrypoint` of lib/pledge/include/ext_pledge_host.h.
    pub fn resolveEntrypoint(self: *const Store, request: EntrypointRequest) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        const os: [*c]const u8 = if (request.os) |name| name.ptr else null;
        const arch: [*c]const u8 = if (request.arch) |name| name.ptr else null;
        try check(ffi.ext_pledge_store_resolve_entrypoint(self.raw, request.id.ptr, request.contract.ptr, request.version.ptr, request.protocol.ptr, request.reviewed_digest.ptr, os, arch, &out.raw));
        return out;
    }
};
/// A package served by a `Layered` view: its `plugin.json` and the position of the
/// root that holds it.
pub const Served = struct { manifest: Buffer, layer: usize };
/// A read-only view over several roots in priority order, highest first, such as a
/// user root before a system root. An id is served from the first root that holds
/// it; a copy in a lower root is shadowed and never read. If the winning copy does
/// not verify, `load` and the reports fail instead of falling back to a lower one.
/// The view never writes, so a system root is never created or modified through
/// it. Roots are compared as cleaned paths: a repeated root, an empty one, or no
/// root at all is `error.Invalid`. The reports are those of `Store` over every
/// root, one line per id from the root that serves it.
pub const Layered = struct {
    raw: ?*ffi.ext_pledge_layered,
    pub fn init(roots: []const [*:0]const u8, limits: StoreLimits) Error!Layered {
        return initWithManifest(roots, limits, "plugin.json");
    }
    pub fn initWithManifest(roots: []const [*:0]const u8, limits: StoreLimits, manifest: [:0]const u8) Error!Layered {
        const layout: ffi.ext_pledge_store_layout = .{ .manifest_path = manifest.ptr, .fallback_path = null };
        var raw: ?*ffi.ext_pledge_layered = null;
        const c_limits: ffi.ext_pledge_store_limits = .{ .max_artifact_bytes = limits.max_artifact_bytes, .max_tree_files = limits.max_tree_files, .max_tree_bytes = limits.max_tree_bytes };
        try check(ffi.ext_pledge_layered_open_with_layout(@ptrCast(roots.ptr), roots.len, &c_limits, &layout, &raw));
        return .{ .raw = raw };
    }
    pub fn deinit(self: *Layered) void {
        ffi.ext_pledge_layered_close(self.raw);
        self.raw = null;
    }
    /// Reads and verifies the package from the first root that holds `id`.
    /// `error.NotFound` means no root holds it.
    pub fn load(self: *const Layered, id: [:0]const u8) Error!Served {
        var out: Buffer = .{};
        errdefer out.deinit();
        var layer: usize = 0;
        try check(ffi.ext_pledge_layered_load(self.raw, id.ptr, &out.raw, &layer));
        return .{ .manifest = out, .layer = layer };
    }
    pub fn list(self: *const Layered) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_layered_list(self.raw, &out.raw));
        return out;
    }
    pub fn verify(self: *const Layered) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_layered_verify(self.raw, &out.raw));
        return out;
    }
    /// As `Store.listUnverified` over every root; the result is unverified.
    pub fn listUnverified(self: *const Layered) Error!Buffer {
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_layered_list_unverified(self.raw, &out.raw));
        return out;
    }
};
/// Loopback data endpoints: the engine's rules for admitting an endpoint a host
/// hands a plugin. An outcome is a status and never text, because an endpoint is a
/// credential: `error.Invalid` for a malformed one, `error.Denied` for one the
/// policy does not admit and `error.Expired` for one that has run out. Granting
/// the endpoint (its lifetime, one-time tokens, dialing) stays with the caller.
pub const endpoint = struct {
    /// Checks the shape rules alone: strict decoding, scheme, loopback address,
    /// path, token and expiry. `json` is the endpoint as JSON.
    pub fn check(json: []const u8) Error!void {
        var out = try service("endpoint.check", json);
        out.deinit();
    }
    /// Checks the shape rules and the policy, the JSON of
    /// `{"schemes":[...],"maxLifetimeMilliseconds":n,"now":"RFC 3339"}` with every
    /// field optional (a policy that names no scheme admits nothing). `scratch`
    /// holds the engine's input, `{"endpoint":...,"policy":...}`; `error.Capacity`
    /// when it is too small.
    pub fn validate(json: []const u8, policy: []const u8, scratch: []u8) Error!void {
        const head = "{\"endpoint\":";
        const middle = ",\"policy\":";
        const total = head.len + json.len + middle.len + policy.len + 1;
        if (total > scratch.len) return error.Capacity;
        var at: usize = 0;
        @memcpy(scratch[at .. at + head.len], head);
        at += head.len;
        @memcpy(scratch[at .. at + json.len], json);
        at += json.len;
        @memcpy(scratch[at .. at + middle.len], middle);
        at += middle.len;
        @memcpy(scratch[at .. at + policy.len], policy);
        at += policy.len;
        scratch[at] = '}';
        at += 1;
        var out = try service("endpoint.validate", scratch[0..at]);
        out.deinit();
    }
};
pub fn sha256(input: []const u8) [32]u8 {
    var result: [32]u8 = undefined;
    check(ffi.ext_pledge_sha256(input.ptr, input.len, &result)) catch unreachable;
    return result;
}
pub fn verifyArtifacts(manifest: []const u8, root: [:0]const u8) Error!void {
    try check(ffi.ext_pledge_package_verify(manifest.ptr, manifest.len, root.ptr));
}
pub fn directoryDigest(root: [:0]const u8) Error![32]u8 {
    var result: [32]u8 = undefined;
    try check(ffi.ext_pledge_directory_digest(root.ptr, &result));
    return result;
}
test "shared services and cancellation" {
    var cancel = try Cancellation.init();
    defer cancel.deinit();
    try std.testing.expect(!cancel.isSignaled());
    cancel.signal();
    try std.testing.expect(cancel.isSignaled());
    var result = try service("protocol.negotiate", "{\"preferred\":[\"ext.io.pc/v1\"],\"offered\":[\"ext.io.pc/v1\"]}");
    defer result.deinit();
    try std.testing.expectEqualStrings("\"ext.io.pc/v1\"", result.bytes());
    try std.testing.expectEqualSlices(u8, &.{ 0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad }, &sha256("abc"));
}
fn denied(_: ?*anyopaque, _: [*c]const u8, _: usize) callconv(.c) i32 {
    return 1;
}
fn echo(_: ?*anyopaque, _: ?*anyopaque, _: [*c]const u8, _: usize, _: u32, emit: ffi.ext_pledge_guest_emit, sink: ?*anyopaque) callconv(.c) i32 {
    return emit.?(sink, ffi.EXT_PLEDGE_GUEST_PAYLOAD, "7", 1);
}
const fixture = "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"test\",\"revision\":\"r1\"},\"contracts\":[{\"name\":\"test\",\"version\":\"v1\",\"operations\":[{\"name\":\"echo\"}]}]}";
test "host and guest binding ownership" {
    var host = try Host.init(.{ .executable = "/not-launched" }, fixture, .{ .verify = denied, .authorize = denied });
    defer host.deinit();
    try std.testing.expectError(error.Denied, host.start(.{}));
    try std.testing.expectEqual(@as(ffi.ext_pledge_host_state, ffi.EXT_PLEDGE_HOST_FAILED), host.state());
    try std.testing.expectError(error.Invalid, host.invoke("{}", .{}));
    try std.testing.expectError(error.Invalid, host.call("{}", .{}));
    try host.drain(.{});
    host.close();
    var guest = try Guest.init(.{ .abi_version = ffi.EXT_PLEDGE_HOST_ABI_VERSION, .struct_size = @sizeOf(ffi.ext_pledge_guest_options), .descriptor = fixture, .descriptor_len = fixture.len, .max_call_ms = 1000, .user = null, .handle = echo });
    defer guest.deinit();
    var desc = try guest.descriptor();
    defer desc.deinit();
    try std.testing.expectEqualStrings(fixture, desc.bytes());
    var response = try guest.invoke("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"1\",\"plugin\":{\"id\":\"test\",\"revision\":\"r1\"},\"contract\":{\"name\":\"test\",\"version\":\"v1\"},\"operation\":\"echo\",\"deadline\":\"2050-01-01T00:00:00Z\"}", 1000, null);
    defer response.deinit();
    try std.testing.expect(std.mem.indexOf(u8, response.bytes(), "\"payload\":7") != null);
}
fn counting(user: ?*anyopaque, _: ?*anyopaque, _: [*c]const u8, _: usize, _: u32, emit: ffi.ext_pledge_guest_emit, sink: ?*anyopaque) callconv(.c) i32 {
    const calls: *usize = @ptrCast(@alignCast(user.?));
    calls.* += 1;
    return emit.?(sink, ffi.EXT_PLEDGE_GUEST_PAYLOAD, "7", 1);
}
fn conformanceRequest(buffer: []u8, id: []const u8, version: []const u8, operation: []const u8, deadline: []const u8) ![]const u8 {
    return std.fmt.bufPrint(buffer, "{{\"apiVersion\":\"{s}\",\"id\":\"{s}\",\"plugin\":{{\"id\":\"test\",\"revision\":\"r1\"}},\"contract\":{{\"name\":\"test\",\"version\":\"v1\"}},\"operation\":\"{s}\"{s}}}", .{ version, id, operation, deadline });
}
// A request that does not match the descriptor is answered by the engine, for every binding, as a
// public invalid_request response that echoes its id; one with no usable id, or that is not a
// request, is a failed call (error.Invalid). The handler is never called for either.
test "malformed requests" {
    var calls: usize = 0;
    var guest = try Guest.init(.{ .abi_version = ffi.EXT_PLEDGE_HOST_ABI_VERSION, .struct_size = @sizeOf(ffi.ext_pledge_guest_options), .descriptor = fixture, .descriptor_len = fixture.len, .max_call_ms = 1000, .user = &calls, .handle = counting });
    defer guest.deinit();
    var first: [320]u8 = undefined;
    var second: [320]u8 = undefined;
    var third: [320]u8 = undefined;
    var fourth: [320]u8 = undefined;
    const deadline = ",\"deadline\":\"2099-01-01T00:00:00Z\"";
    var ok = try guest.invoke(try conformanceRequest(&first, "1", "ext.io.pc/v1", "echo", deadline), 1000, null);
    defer ok.deinit();
    try std.testing.expect(std.mem.indexOf(u8, ok.bytes(), "\"payload\":7") != null);
    try std.testing.expectEqual(@as(usize, 1), calls);
    calls = 0;
    const mismatched = [_][]const u8{
        try conformanceRequest(&second, "1", "ext.io.pc/v1", "nope", deadline),
        try conformanceRequest(&third, "1", "ext.io.pc/v1", "echo", ""),
        try conformanceRequest(&fourth, "1", "ext.plugin/v2", "echo", deadline),
    };
    for (mismatched) |bad| {
        var reply = try guest.invoke(bad, 1000, null);
        defer reply.deinit();
        const text = reply.bytes();
        try std.testing.expect(std.mem.indexOf(u8, text, "\"id\":\"1\"") != null);
        try std.testing.expect(std.mem.indexOf(u8, text, "\"code\":\"invalid_request\"") != null);
        try std.testing.expect(std.mem.indexOf(u8, text, "\"payload\"") == null);
    }
    for ([_][]const u8{ "", "{", "[]", "7", "{}", "{\"id\":1}", "{\"id\":\"\"}", "{\"id\":\"-bad\"}" }) |bad| {
        try std.testing.expectError(error.Invalid, guest.invoke(bad, 1000, null));
    }
    try std.testing.expectEqual(@as(usize, 0), calls);
}

/// C owns instance admission, revisions and lifecycle. User callback state must
/// outlive the manager. Close, join calls/release leases, then deinit once.
pub const Instances = struct {
    raw: ?*ffi.ext_pledge_instances,
    pub fn init(options: ffi.ext_pledge_instance_options) Error!Instances {
        var o = options;
        o.struct_size = @sizeOf(ffi.ext_pledge_instance_options);
        var raw: ?*ffi.ext_pledge_instances = null;
        try check(ffi.ext_pledge_instances_create(&o, &raw));
        return .{ .raw = raw };
    }
    pub fn configure(self: *const Instances, key: []const u8, revision: []const u8, config: []const u8, options: CallOptions) Error!void {
        var o = options.raw();
        try check(ffi.ext_pledge_instances_configure(self.raw, key.ptr, key.len, revision.ptr, revision.len, config.ptr, config.len, &o));
    }
    pub fn acquire(self: *const Instances, key: []const u8) Error!Lease {
        var raw: ?*ffi.ext_pledge_lease = null;
        try check(ffi.ext_pledge_instances_acquire(self.raw, key.ptr, key.len, &raw));
        return .{ .raw = raw };
    }
    pub fn remove(self: *const Instances, key: []const u8) Error!void {
        try check(ffi.ext_pledge_instances_remove(self.raw, key.ptr, key.len));
    }
    pub fn close(self: *const Instances, options: CallOptions) Error!void {
        var o = options.raw();
        try check(ffi.ext_pledge_instances_close(self.raw, &o));
    }
    /// Draining leaves the handle owned by the caller; release leases and retry.
    pub fn deinit(self: *Instances) Error!void {
        try check(ffi.ext_pledge_instances_destroy(self.raw));
        self.raw = null;
    }
};
pub const Lease = struct {
    raw: ?*ffi.ext_pledge_lease,
    /// T must match the type produced by the factory. Borrowed until release.
    pub fn value(self: *const Lease, comptime T: type) ?*T {
        return @ptrCast(@alignCast(ffi.ext_pledge_lease_value(self.raw)));
    }
    pub fn revision(self: *const Lease) []const u8 {
        var n: usize = 0;
        const p = ffi.ext_pledge_lease_revision(self.raw, &n);
        return if (n == 0) &.{} else p[0..n];
    }
    /// Consumes the lease even if disposal returns an error. Do not copy leases.
    pub fn release(self: *Lease) Error!void {
        if (self.raw == null) return;
        const status = ffi.ext_pledge_lease_release(self.raw);
        self.raw = null;
        try check(status);
    }
};
pub const StreamID = struct {
    storage: [49]u8,
    pub fn text(self: *const StreamID) [:0]const u8 {
        return self.storage[0..48 :0];
    }
};
/// Close may run concurrently with reads; the reader callback must unblock.
/// Release runs after close and all reads join. Callback state outlives deinit.
pub const Streams = struct {
    raw: ?*ffi.ext_pledge_streams,
    pub fn init(options: ffi.ext_pledge_stream_options) Error!Streams {
        var o = options;
        o.struct_size = @sizeOf(ffi.ext_pledge_stream_options);
        var raw: ?*ffi.ext_pledge_streams = null;
        try check(ffi.ext_pledge_streams_create(&o, &raw));
        return .{ .raw = raw };
    }
    pub fn open(self: *const Streams, scope: []const u8, parameters: []const u8, options: CallOptions) Error!StreamID {
        var o = options.raw();
        var out: Buffer = .{};
        defer out.deinit();
        try check(ffi.ext_pledge_streams_open(self.raw, scope.ptr, scope.len, parameters.ptr, parameters.len, &o, &out.raw));
        const bytes = out.bytes();
        if (bytes.len != 50 or bytes[0] != '"' or bytes[49] != '"') return error.Mismatch;
        var id: StreamID = undefined;
        @memcpy(id.storage[0..48], bytes[1..49]);
        id.storage[48] = 0;
        return id;
    }
    pub fn read(self: *const Streams, scope: []const u8, id: [:0]const u8, sequence: u64, limit: u32, options: CallOptions) Error!Buffer {
        var o = options.raw();
        var out: Buffer = .{};
        errdefer out.deinit();
        try check(ffi.ext_pledge_streams_read(self.raw, scope.ptr, scope.len, id.ptr, sequence, limit, &o, &out.raw));
        return out;
    }
    pub fn remove(self: *const Streams, scope: []const u8, id: [:0]const u8) Error!void {
        try check(ffi.ext_pledge_streams_remove(self.raw, scope.ptr, scope.len, id.ptr));
    }
    pub fn close(self: *const Streams) Error!void {
        try check(ffi.ext_pledge_streams_close(self.raw));
    }
    pub fn deinit(self: *Streams) Error!void {
        try check(ffi.ext_pledge_streams_destroy(self.raw));
        self.raw = null;
    }
};
const ResourceFixture = struct {
    disposed: usize = 0,
    closed: usize = 0,
    value: u32 = 7,
    fn validate(_: ?*anyopaque, _: [*c]const u8, _: usize) callconv(.c) i32 {
        return ffi.EXT_PLEDGE_OK;
    }
    fn create(user: ?*anyopaque, _: [*c]const ffi.ext_pledge_call_options, _: ?*const ffi.ext_pledge_cancel, _: [*c]const u8, _: usize, _: [*c]const u8, _: usize, out: [*c]?*anyopaque) callconv(.c) i32 {
        const self: *ResourceFixture = @ptrCast(@alignCast(user));
        out.* = &self.value;
        return ffi.EXT_PLEDGE_OK;
    }
    fn dispose(user: ?*anyopaque, _: ?*anyopaque) callconv(.c) i32 {
        const self: *ResourceFixture = @ptrCast(@alignCast(user));
        self.disposed += 1;
        return ffi.EXT_PLEDGE_OK;
    }
    fn open(user: ?*anyopaque, _: [*c]const ffi.ext_pledge_call_options, _: ?*const ffi.ext_pledge_cancel, _: [*c]const u8, _: usize, out: [*c]?*anyopaque) callconv(.c) i32 {
        out.* = user;
        return ffi.EXT_PLEDGE_OK;
    }
    fn read(_: ?*anyopaque, _: ?*anyopaque, _: [*c]const ffi.ext_pledge_call_options, _: ?*const ffi.ext_pledge_cancel, _: u32, emit: ffi.ext_pledge_emit, sink: ?*anyopaque) callconv(.c) i32 {
        const data = "{\"items\":[7],\"done\":false}";
        return emit.?(sink, data, data.len);
    }
    fn close(user: ?*anyopaque, _: ?*anyopaque) callconv(.c) i32 {
        const self: *ResourceFixture = @ptrCast(@alignCast(user));
        self.closed += 1;
        return ffi.EXT_PLEDGE_OK;
    }
    fn release(user: ?*anyopaque, _: ?*anyopaque) callconv(.c) void {
        const self: *ResourceFixture = @ptrCast(@alignCast(user));
        self.disposed += 1;
    }
};
test "instance leases and scoped stream ownership" {
    var fixture_state: ResourceFixture = .{};
    var instances = try Instances.init(.{ .struct_size = 0, .capacity = 2, .user = &fixture_state, .validate = ResourceFixture.validate, .create = ResourceFixture.create, .dispose = ResourceFixture.dispose, .observe = null });
    try instances.configure("key", "r1", "null", .{});
    var lease = try instances.acquire("key");
    try std.testing.expectEqual(@as(u32, 7), lease.value(u32).?.*);
    try std.testing.expectEqualStrings("r1", lease.revision());
    try instances.remove("key");
    try std.testing.expectEqual(@as(usize, 0), fixture_state.disposed);
    try lease.release();
    try lease.release();
    try instances.close(.{});
    try instances.deinit();
    try std.testing.expectEqual(@as(usize, 1), fixture_state.disposed);
    fixture_state.disposed = 0;
    var streams = try Streams.init(.{ .struct_size = 0, .capacity = 1, .max_age_ms = 10000, .user = &fixture_state, .open = ResourceFixture.open, .read = ResourceFixture.read, .close = ResourceFixture.close, .release = ResourceFixture.release });
    const id = try streams.open("alice", "null", .{});
    try std.testing.expectError(error.Denied, streams.read("bob", id.text(), 1, 1, .{}));
    var batch = try streams.read("alice", id.text(), 1, 1, .{});
    defer batch.deinit();
    try std.testing.expect(std.mem.indexOf(u8, batch.bytes(), "[7]") != null);
    try std.testing.expectError(error.Sequence, streams.read("alice", id.text(), 1, 1, .{}));
    try streams.remove("alice", id.text());
    try streams.close();
    try streams.deinit();
    try std.testing.expectEqual(@as(usize, 1), fixture_state.disposed);
    try std.testing.expectEqual(@as(usize, 1), fixture_state.closed);
}

// Progress events, reverse calls and data endpoints. The plugin is the C engine's
// scripted test guest (lib/pledge/tests/reverse.c), started as
// `<guest> --guest <mode>`. The tests need three paths from the environment and are
// skipped without them: EXT_REVERSE_TEST_GUEST (the built ext_reverse_test),
// EXT_REVERSE_TEST_DESCRIPTOR (the output of `ext_reverse_test --descriptor`) and,
// for the endpoint fixture, EXT_ENDPOINT_CASES (lib/pledge/testdata/v1/endpoint-cases.json).
// Files are read with libc, as the example host does.
const libc = struct {
    const FILE = opaque {};
    extern fn getenv([*c]const u8) ?[*:0]const u8;
    extern fn fopen([*c]const u8, [*c]const u8) ?*FILE;
    extern fn fclose(*FILE) c_int;
    extern fn fread([*c]u8, usize, usize, *FILE) usize;
    extern fn fwrite([*c]const u8, usize, usize, *FILE) usize;
    extern fn mkdir([*c]const u8, c_uint) c_int;
    extern fn rename([*c]const u8, [*c]const u8) c_int;
    extern fn mkdtemp([*c]u8) ?[*:0]u8;
    extern fn system([*c]const u8) c_int;
};
fn environment(name: [*:0]const u8) ?[:0]const u8 {
    const value = libc.getenv(name) orelse return null;
    return std.mem.span(value);
}
fn readFile(path: [:0]const u8, buffer: []u8) ![]const u8 {
    const file = libc.fopen(path.ptr, "rb") orelse return error.ReadFailed;
    defer _ = libc.fclose(file);
    const n = libc.fread(buffer.ptr, 1, buffer.len, file);
    if (n == buffer.len) return error.ReadFailed; // too large for the buffer
    return buffer[0..n];
}
fn allow(_: ?*anyopaque, _: [*c]const u8, _: usize) callconv(.c) i32 {
    return 0;
}
const ReverseFixture = struct {
    authorized: usize = 0,
    handled: usize = 0,
    last: [512]u8 = undefined,
    last_len: usize = 0,
    fn authorize(user: ?*anyopaque, _: [*c]const ffi.ext_pledge_call_options, p: [*c]const u8, n: usize) callconv(.c) i32 {
        const self: *ReverseFixture = @ptrCast(@alignCast(user));
        self.authorized += 1;
        return if (std.mem.indexOf(u8, p[0..n], "\"operation\":\"secret\"") != null) 1 else 0;
    }
    fn handle(user: ?*anyopaque, _: [*c]const ffi.ext_pledge_call_options, p: [*c]const u8, n: usize, emit: ffi.ext_pledge_reverse_emit, sink: ?*anyopaque) callconv(.c) i32 {
        const self: *ReverseFixture = @ptrCast(@alignCast(user));
        self.handled += 1;
        const request = p[0..n];
        const keep = @min(request.len, self.last.len);
        @memcpy(self.last[0..keep], request[0..keep]);
        self.last_len = keep;
        if (std.mem.indexOf(u8, request, "\"operation\":\"sign\"") != null) return emit.?(sink, ffi.EXT_PLEDGE_HOST_REVERSE_PAYLOAD, "\"signed\"", 8);
        if (std.mem.indexOf(u8, request, "\"operation\":\"errok\"") != null) {
            const failure = "{\"code\":\"policy\",\"message\":\"refused for you\",\"retryAfterMilliseconds\":5}";
            return emit.?(sink, ffi.EXT_PLEDGE_HOST_REVERSE_PUBLIC_ERROR, failure, failure.len);
        }
        return ffi.EXT_PLEDGE_IO;
    }
};
const Events = struct {
    count: usize = 0,
    text: [2][64]u8 = undefined,
    len: [2]usize = .{ 0, 0 },
    fn collect(user: ?*anyopaque, json: [*c]const u8, n: usize) callconv(.c) void {
        const self: *Events = @ptrCast(@alignCast(user));
        if (self.count < 2 and n <= 64) {
            @memcpy(self.text[self.count][0..n], json[0..n]);
            self.len[self.count] = n;
        }
        self.count += 1;
    }
};
const run_request = "{\"contract\":{\"name\":\"reverse.test\",\"version\":\"v1\"},\"operation\":\"run\",\"payload\":{}}";
fn openScripted(guest: [:0]const u8, descriptor: []const u8, mode: [*:0]const u8, services: ?*ReverseFixture) !Host {
    const arguments = [_][*:0]const u8{ "--guest", mode };
    var host = try Host.init(.{ .executable = guest, .arguments = &arguments }, descriptor, .{ .verify = allow, .authorize = allow });
    errdefer host.deinit();
    if (services) |fixture_state| {
        try host.setServices(.{ .authorize = ReverseFixture.authorize, .handle = ReverseFixture.handle, .user = fixture_state, .timeout_ms = 150, .max_payload_bytes = 64 });
    }
    try host.start(.{});
    return host;
}
test "reverse calls and progress events through a scripted plugin" {
    const guest = environment("EXT_REVERSE_TEST_GUEST") orelse return error.SkipZigTest;
    const descriptor_path = environment("EXT_REVERSE_TEST_DESCRIPTOR") orelse return error.SkipZigTest;
    var descriptor_buffer: [8192]u8 = undefined;
    const descriptor = try readFile(descriptor_path, &descriptor_buffer);
    // A request the host's hooks answer: the plugin's reply carries the answer.
    var state: ReverseFixture = .{};
    var host = try openScripted(guest, descriptor, "call:sign", &state);
    var reply = try host.call(run_request, .{});
    try std.testing.expect(std.mem.indexOf(u8, reply.bytes(), "\"id\":\"g1\",\"payload\":\"signed\"") != null);
    reply.deinit();
    try std.testing.expectEqual(@as(usize, 1), state.authorized);
    try std.testing.expectEqual(@as(usize, 1), state.handled);
    try std.testing.expect(std.mem.indexOf(u8, state.last[0..state.last_len], "\"surface\":\"signing\"") != null);
    try std.testing.expect(std.mem.indexOf(u8, state.last[0..state.last_len], "\"parent\":\"1\"") != null);
    host.deinit();
    // The policy denies before the handler runs.
    state = .{};
    host = try openScripted(guest, descriptor, "call:secret", &state);
    reply = try host.call(run_request, .{});
    try std.testing.expect(std.mem.indexOf(u8, reply.bytes(), "\"code\":\"denied\"") != null);
    reply.deinit();
    try std.testing.expectEqual(@as(usize, 0), state.handled);
    host.deinit();
    // A public error reaches the plugin unchanged; a failing handler does not.
    state = .{};
    host = try openScripted(guest, descriptor, "call:errok", &state);
    reply = try host.call(run_request, .{});
    try std.testing.expect(std.mem.indexOf(u8, reply.bytes(), "\"code\":\"policy\",\"message\":\"refused for you\",\"retryAfterMilliseconds\":5") != null);
    reply.deinit();
    host.deinit();
    host = try openScripted(guest, descriptor, "call:fail", &state);
    reply = try host.call(run_request, .{});
    try std.testing.expect(std.mem.indexOf(u8, reply.bytes(), "\"code\":\"operation_failed\"") != null);
    reply.deinit();
    host.deinit();
    // The engine refuses what the plugin did not declare, without asking the hooks.
    state = .{};
    host = try openScripted(guest, descriptor, "call:nothere", &state);
    reply = try host.call(run_request, .{});
    try std.testing.expect(std.mem.indexOf(u8, reply.bytes(), "\"code\":\"reverse_undeclared\"") != null);
    reply.deinit();
    try std.testing.expectEqual(@as(usize, 0), state.authorized);
    host.deinit();
    // A host that offers no services answers every request as unavailable.
    host = try openScripted(guest, descriptor, "call:sign", null);
    reply = try host.call(run_request, .{});
    try std.testing.expect(std.mem.indexOf(u8, reply.bytes(), "\"code\":\"reverse_unavailable\"") != null);
    reply.deinit();
    host.deinit();
    // Events arrive in order before the result, between reverse calls.
    state = .{};
    var events: Events = .{};
    host = try openScripted(guest, descriptor, "interleave", &state);
    reply = try host.callProgress(run_request, .{}, .{ .deliver = Events.collect, .user = &events });
    try std.testing.expect(std.mem.indexOf(u8, reply.bytes(), "\"payload\":\"signed\"") != null);
    reply.deinit();
    try std.testing.expectEqual(@as(usize, 2), events.count);
    try std.testing.expectEqualStrings("{\"kind\":\"log\",\"text\":\"one\"}", events.text[0][0..events.len[0]]);
    try std.testing.expectEqualStrings("{\"kind\":\"log\",\"text\":\"two\"}", events.text[1][0..events.len[1]]);
    // Without a callback the events are limited and discarded, and the call works.
    reply = try host.callProgress(run_request, .{}, .{});
    try std.testing.expect(std.mem.indexOf(u8, reply.bytes(), "\"payload\":\"signed\"") != null);
    reply.deinit();
    try std.testing.expectEqual(@as(usize, 2), events.count);
    host.deinit();
}
test "a plugin that breaks the framing ends the session" {
    const guest = environment("EXT_REVERSE_TEST_GUEST") orelse return error.SkipZigTest;
    const descriptor_path = environment("EXT_REVERSE_TEST_DESCRIPTOR") orelse return error.SkipZigTest;
    var descriptor_buffer: [8192]u8 = undefined;
    const descriptor = try readFile(descriptor_path, &descriptor_buffer);
    var state: ReverseFixture = .{};
    var host = try openScripted(guest, descriptor, "wrongparent", &state);
    defer host.deinit();
    try std.testing.expectError(error.Protocol, host.call(run_request, .{}));
    try std.testing.expectEqual(@as(ffi.ext_pledge_host_state, ffi.EXT_PLEDGE_HOST_FAILED), host.state());
}
test "services are offered before the host starts" {
    var state: ReverseFixture = .{};
    var host = try Host.init(.{ .executable = "/not-launched" }, fixture, .{ .verify = allow, .authorize = allow });
    defer host.deinit();
    try host.setServices(.{ .authorize = ReverseFixture.authorize, .handle = ReverseFixture.handle, .user = &state });
    // A bound out of range is refused.
    try std.testing.expectError(error.Invalid, host.setServices(.{ .authorize = ReverseFixture.authorize, .handle = ReverseFixture.handle, .max_in_flight = 1025 }));
}
const sample_endpoint = "{\"scheme\":\"ws\",\"address\":\"localhost:80\",\"expiresAt\":\"2030-01-01T00:30:00Z\"}";
test "data endpoints answer with statuses" {
    var scratch: [1024]u8 = undefined;
    try endpoint.check(sample_endpoint);
    try std.testing.expectError(error.Invalid, endpoint.check("[]"));
    try std.testing.expectError(error.Invalid, endpoint.check(""));
    try endpoint.validate(sample_endpoint, "{\"schemes\":[\"ws\"],\"now\":\"2030-01-01T00:00:00Z\"}", &scratch);
    // A policy that names no scheme admits nothing.
    try std.testing.expectError(error.Denied, endpoint.validate(sample_endpoint, "{\"now\":\"2030-01-01T00:00:00Z\"}", &scratch));
    try std.testing.expectError(error.Expired, endpoint.validate(sample_endpoint, "{\"schemes\":[\"ws\"],\"now\":\"2030-01-01T01:00:00Z\"}", &scratch));
    try std.testing.expectError(error.Capacity, endpoint.validate(sample_endpoint, "{}", scratch[0..8]));
}
/// The end of the JSON value that starts at `i`.
fn valueEnd(b: []const u8, start: usize) usize {
    var i = start;
    var depth: usize = 0;
    var quoted = false;
    while (i < b.len) : (i += 1) {
        const c = b[i];
        if (quoted) {
            if (c == '\\') {
                i += 1;
            } else if (c == '"') {
                quoted = false;
                if (depth == 0) return i + 1;
            }
        } else switch (c) {
            '"' => quoted = true,
            '{', '[' => depth += 1,
            '}', ']' => {
                if (depth == 0) return i;
                depth -= 1;
                if (depth == 0) return i + 1;
            },
            ',' => {
                if (depth == 0) return i;
            },
            else => {},
        }
    }
    return i;
}
/// The raw JSON text of a top-level member of the object `s`.
fn member(s: []const u8, key: []const u8) []const u8 {
    var i: usize = std.mem.indexOfScalar(u8, s, '{').? + 1;
    while (i < s.len) {
        while (i < s.len and (s[i] == ' ' or s[i] == ',' or s[i] == '\t')) i += 1;
        if (i >= s.len or s[i] != '"') break;
        const name_end = std.mem.indexOfScalarPos(u8, s, i + 1, '"').?;
        const name = s[i + 1 .. name_end];
        i = name_end + 1;
        while (i < s.len and (s[i] == ' ' or s[i] == ':' or s[i] == '\t')) i += 1;
        const stop = valueEnd(s, i);
        if (std.mem.eql(u8, name, key)) return s[i..stop];
        i = stop;
    }
    return "";
}
fn outcome(result: Error!void) []const u8 {
    result catch |err| return switch (err) {
        error.Invalid => "invalid",
        error.Denied => "denied",
        error.Expired => "expired",
        else => "error",
    };
    return "ok";
}
test "data endpoints reproduce every outcome of the shared fixture" {
    const path = environment("EXT_ENDPOINT_CASES") orelse return error.SkipZigTest;
    var buffer: [262144]u8 = undefined;
    const data = try readFile(path, &buffer);
    var scratch: [4096]u8 = undefined;
    var total: usize = 0;
    var lines = std.mem.splitScalar(u8, data, '\n');
    while (lines.next()) |raw| {
        const line = std.mem.trim(u8, raw, " \t\r,");
        if (!std.mem.startsWith(u8, line, "{\"name\"")) continue;
        const endpoint_json = member(line, "endpoint");
        const policy = member(line, "policy");
        const want_check = std.mem.trim(u8, member(line, "check"), "\"");
        const want_validate = std.mem.trim(u8, member(line, "validate"), "\"");
        try std.testing.expectEqualStrings(want_check, outcome(endpoint.check(endpoint_json)));
        try std.testing.expectEqualStrings(want_validate, outcome(endpoint.validate(endpoint_json, policy, &scratch)));
        total += 1;
    }
    try std.testing.expectEqual(@as(usize, 213), total);
}

fn writeFile(path: [:0]const u8, body: []const u8) !void {
    const file = libc.fopen(path.ptr, "wb") orelse return error.WriteFailed;
    defer _ = libc.fclose(file);
    if (body.len != 0 and libc.fwrite(body.ptr, 1, body.len, file) != body.len) return error.WriteFailed;
}
fn printZ(a: std.mem.Allocator, comptime format: []const u8, args: anytype) ![:0]u8 {
    const text = try std.fmt.allocPrint(a, format ++ "\x00", args);
    return text[0 .. text.len - 1 :0];
}
/// A source package at `dir`: src/main.py holding `body`, under `id` at `revision`.
fn writePackage(a: std.mem.Allocator, dir: [:0]const u8, id: []const u8, revision: []const u8, contract: []const u8, body: []const u8) !void {
    _ = libc.mkdir(dir.ptr, 0o700);
    try std.testing.expectEqual(@as(c_int, 0), libc.mkdir((try printZ(a, "{s}/src", .{dir})).ptr, 0o700));
    try writeFile(try printZ(a, "{s}/src/main.py", .{dir}), body);
    const digest = sha256(body);
    var hex: [64]u8 = undefined;
    const digits = "0123456789abcdef";
    for (digest, 0..) |byte, i| {
        hex[2 * i] = digits[byte >> 4];
        hex[2 * i + 1] = digits[byte & 15];
    }
    const manifest = try std.fmt.allocPrint(a, "{{\"apiVersion\":\"ext.io/v1\",\"kind\":\"package\",\"identity\":{{\"id\":\"{s}\",\"revision\":\"{s}\"}},\"contracts\":[{{\"name\":\"{s}\",\"version\":\"v1\",\"operations\":[{{\"name\":\"read\"}}]}}],\"artifacts\":[{{\"name\":\"main\",\"path\":\"src/main.py\",\"sha256\":\"{s}\"}}]}}", .{ id, revision, contract, hex });
    try writeFile(try printZ(a, "{s}/plugin.json", .{dir}), manifest);
}
test "package writers coordinate mutations and preserve replacement ownership" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    var template = "/tmp/ext-zig-writer-XXXXXX".*;
    const base = std.mem.span(libc.mkdtemp(&template) orelse return error.IO);
    const cleanup = try printZ(a, "rm -rf '{s}'", .{base});
    defer _ = libc.system(cleanup.ptr);
    const home = try printZ(a, "{s}/home", .{base});
    const lock = try printZ(a, "{s}/.package-write.lock", .{home});
    var store = try Store.init(try printZ(a, "{s}/plugins", .{home}), .{});
    defer store.deinit();
    const source = try printZ(a, "{s}/source", .{base});
    try writePackage(a, source, "example/writer", "v1", "example.read", "ok");
    {
        var writer = try PackageWriter.init(home);
        defer writer.deinit();
        try std.testing.expectError(error.Exists, PackageWriter.init(home));
        var installed = try store.install(source, .{});
        defer installed.deinit();
        var loaded = try store.load("example/writer");
        defer loaded.deinit();
        try std.testing.expectEqualStrings(installed.bytes(), loaded.bytes());
        try store.remove("example/writer");
    }
    var writer = try PackageWriter.init(home);
    defer writer.deinit();
    try std.testing.expectEqual(@as(c_int, 0), libc.rename(lock.ptr, (try printZ(a, "{s}/old", .{home})).ptr));
    var replacement = try PackageWriter.init(home);
    defer replacement.deinit();
    try std.testing.expectError(error.Mismatch, writer.close());
    try writer.close();
    try std.testing.expectError(error.Exists, PackageWriter.init(home));
    try replacement.close();
    try replacement.close();
    try std.testing.expectError(error.Invalid, PackageWriter.init("bad\x00path"));
}

test "the package store installs, upgrades, replaces and removes" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    var template = "/tmp/ext-zig-store-XXXXXX".*;
    const base = std.mem.span(libc.mkdtemp(&template) orelse return error.SkipZigTest);
    const cleanup = try printZ(a, "rm -rf '{s}'", .{base});
    defer _ = libc.system(cleanup.ptr);
    const root = try printZ(a, "{s}/store", .{base});
    var store = try Store.init(root, .{});
    defer store.deinit();

    // an empty store has nothing to find, and a failed call does not make the root
    var ids = try store.ids();
    try std.testing.expectEqualStrings("[]", ids.bytes());
    ids.deinit();
    try std.testing.expectError(error.NotFound, store.load("example/a"));
    try std.testing.expectError(error.NotFound, store.remove("example/a"));
    try std.testing.expectError(error.Invalid, store.load("../bad"));
    try std.testing.expectError(error.Invalid, store.remove("Bad"));
    const first = try printZ(a, "{s}/s1", .{base});
    try writePackage(a, first, "example/a", "r1", "example.read", "one");
    try std.testing.expectError(error.NotFound, store.upgrade(first, .{}));

    // install returns plugin.json as the source had it, and never replaces
    var source: [4096]u8 = undefined;
    const written = try readFile(try printZ(a, "{s}/plugin.json", .{first}), &source);
    var installed = try store.install(first, .{});
    try std.testing.expectEqualStrings(written, installed.bytes());
    installed.deinit();
    try std.testing.expectError(error.Exists, store.install(first, .{}));
    ids = try store.ids();
    try std.testing.expectEqualStrings("[\"example/a\"]", ids.bytes());
    ids.deinit();
    var loaded = try store.load("example/a");
    try std.testing.expectEqualStrings(written, loaded.bytes());
    loaded.deinit();
    var copy: [16]u8 = undefined;
    const main_py = try readFile(try printZ(a, "{s}/example%2fa/src/main.py", .{root}), &copy);
    try std.testing.expectEqualStrings("one", main_py);

    // upgrade keeps the id and contracts and needs a new revision
    const second = try printZ(a, "{s}/s2", .{base});
    try writePackage(a, second, "example/a", "r2", "example.read", "two");
    var upgraded = try store.upgrade(second, .{});
    upgraded.deinit();
    try std.testing.expectEqualStrings("two", try readFile(try printZ(a, "{s}/example%2fa/src/main.py", .{root}), &copy));
    try std.testing.expectError(error.Invalid, store.upgrade(second, .{}));
    const other = try printZ(a, "{s}/s3", .{base});
    try writePackage(a, other, "example/a", "r3", "example.write", "three");
    try std.testing.expectError(error.Mismatch, store.upgrade(other, .{}));
    try std.testing.expectEqualStrings("two", try readFile(try printZ(a, "{s}/example%2fa/src/main.py", .{root}), &copy));
    // replace may change the contracts
    var replaced = try store.replace(other, .{});
    replaced.deinit();
    try std.testing.expectEqualStrings("three", try readFile(try printZ(a, "{s}/example%2fa/src/main.py", .{root}), &copy));

    // a source that is not what its manifest says is not installed
    const bad = try printZ(a, "{s}/s4", .{base});
    try writePackage(a, bad, "example/b", "r1", "example.read", "bee");
    try writeFile(try printZ(a, "{s}/src/main.py", .{bad}), "changed");
    try std.testing.expectError(error.Mismatch, store.install(bad, .{}));
    try std.testing.expectError(error.NotFound, store.load("example/b"));

    try store.remove("example/a");
    try std.testing.expectError(error.NotFound, store.remove("example/a"));
    ids = try store.ids();
    try std.testing.expectEqualStrings("[]", ids.bytes());
    ids.deinit();
}
test "the package store reports every entry" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    var template = "/tmp/ext-zig-store-XXXXXX".*;
    const base = std.mem.span(libc.mkdtemp(&template) orelse return error.SkipZigTest);
    const cleanup = try printZ(a, "rm -rf '{s}'", .{base});
    defer _ = libc.system(cleanup.ptr);
    const root = try printZ(a, "{s}/store", .{base});
    var store = try Store.init(root, .{});
    defer store.deinit();

    // a missing root is empty, and asking does not make it
    var report = try store.list();
    try std.testing.expectEqualStrings("[]", report.bytes());
    report.deinit();
    report = try store.verify();
    try std.testing.expectEqualStrings("[]", report.bytes());
    report.deinit();
    report = try store.listUnverified();
    try std.testing.expectEqualStrings("{\"packages\":[],\"problems\":[]}", report.bytes());
    report.deinit();
    try std.testing.expectEqual(@as(c_int, 0), libc.mkdir(root.ptr, 0o700));
    try std.testing.expectEqual(@as(c_int, 0), libc.system((try printZ(a, "rmdir '{s}'", .{root})).ptr));

    const first = try printZ(a, "{s}/s1", .{base});
    try writePackage(a, first, "example/a", "r1", "example.read", "one");
    const second = try printZ(a, "{s}/s2", .{base});
    try writePackage(a, second, "example/b", "r1", "example.read", "two");
    var installed = try store.install(first, .{});
    installed.deinit();
    installed = try store.install(second, .{});
    installed.deinit();

    const clean = try printZ(a, "[{{\"id\":\"example/a\",\"directory\":\"{s}/example%2fa\",\"layer\":0,\"status\":0}},{{\"id\":\"example/b\",\"directory\":\"{s}/example%2fb\",\"layer\":0,\"status\":0}}]", .{ root, root });
    report = try store.verify();
    try std.testing.expectEqualStrings(clean, report.bytes());
    report.deinit();
    report = try store.list();
    try std.testing.expect(std.mem.startsWith(u8, report.bytes(), (try printZ(a, "[{{\"id\":\"example/a\",\"directory\":\"{s}/example%2fa\",\"layer\":0,\"manifest\":{{", .{root}))));
    try std.testing.expect(std.mem.indexOf(u8, report.bytes(), "\"id\":\"example/b\",\"directory\"") != null);
    report.deinit();

    // verify reports a bad entry and goes on; list fails closed; the unverified
    // listing reads no artifact, so it still has both
    try writeFile(try printZ(a, "{s}/example%2fb/src/main.py", .{root}), "tampered");
    const damaged = try printZ(a, "\"id\":\"example/b\",\"directory\":\"{s}/example%2fb\",\"layer\":0,\"status\":{d}", .{ root, ffi.EXT_PLEDGE_MISMATCH });
    report = try store.verify();
    try std.testing.expect(std.mem.indexOf(u8, report.bytes(), damaged) != null);
    report.deinit();
    try std.testing.expectError(error.Mismatch, store.list());
    report = try store.listUnverified();
    try std.testing.expect(std.mem.indexOf(u8, report.bytes(), "\"id\":\"example/b\",\"directory\"") != null);
    try std.testing.expect(std.mem.indexOf(u8, report.bytes(), "\"problems\":[]}") != null);
    report.deinit();

    // an entry that is not a package is a problem there, an error in list;
    // staging directories are skipped
    try writeFile(try printZ(a, "{s}/stray", .{root}), "x");
    try std.testing.expectEqual(@as(c_int, 0), libc.mkdir((try printZ(a, "{s}/.install-left", .{root})).ptr, 0o700));
    try std.testing.expectError(error.Invalid, store.list());
    report = try store.listUnverified();
    try std.testing.expect(std.mem.indexOf(u8, report.bytes(), "\"id\":\"stray\"") != null);
    try std.testing.expect(std.mem.indexOf(u8, report.bytes(), "install-left") == null);
    report.deinit();
}
fn hexDigest(digest: [32]u8) [64]u8 {
    var hex: [64]u8 = undefined;
    const digits = "0123456789abcdef";
    for (digest, 0..) |byte, i| {
        hex[2 * i] = digits[byte >> 4];
        hex[2 * i + 1] = digits[byte & 15];
    }
    return hex;
}
/// A source package at `dir` serving example/v1 with the artifacts and entrypoints the
/// discovery test chooses between: generic, linux, linux-arm (linux on arm64) and mac.
fn writeRunnable(a: std.mem.Allocator, dir: [:0]const u8, id: []const u8) !void {
    _ = libc.mkdir(dir.ptr, 0o700);
    try std.testing.expectEqual(@as(c_int, 0), libc.mkdir((try printZ(a, "{s}/bin", .{dir})).ptr, 0o700));
    const names = [_][]const u8{ "generic", "linux", "linux-arm", "mac" };
    const platforms = [_][]const u8{ "", ",\"os\":\"linux\"", ",\"os\":\"linux\",\"arch\":\"arm64\"", ",\"os\":\"darwin\"" };
    var artifacts: []const u8 = "";
    for (names, platforms, 0..) |name, platform, i| {
        try writeFile(try printZ(a, "{s}/bin/{s}", .{ dir, name }), name);
        const digest = hexDigest(sha256(name));
        const separator: []const u8 = if (i == 0) "" else ",";
        artifacts = try std.fmt.allocPrint(a, "{s}{s}{{\"name\":\"{s}\",\"path\":\"bin/{s}\",\"sha256\":\"{s}\"{s}}}", .{ artifacts, separator, name, name, digest, platform });
    }
    const entrypoints = "{\"name\":\"main\",\"runtime\":\"argv\",\"artifact\":\"generic\",\"protocols\":[\"example/v1\"]}," ++
        "{\"name\":\"main.linux\",\"runtime\":\"argv\",\"artifact\":\"linux\",\"protocols\":[\"example/v1\"]}," ++
        "{\"name\":\"fast\",\"runtime\":\"argv\",\"artifact\":\"linux-arm\",\"protocols\":[\"example/v1\"]}," ++
        "{\"name\":\"main.darwin\",\"runtime\":\"argv\",\"artifact\":\"mac\",\"protocols\":[\"example/v1\"]}," ++
        "{\"name\":\"wasm\",\"runtime\":\"wasm\",\"artifact\":\"generic\",\"protocols\":[\"example/v1\"]}," ++
        "{\"name\":\"other\",\"runtime\":\"argv\",\"artifact\":\"generic\",\"protocols\":[\"other/v1\"]}";
    const manifest = try std.fmt.allocPrint(a, "{{\"apiVersion\":\"ext.io/v1\",\"kind\":\"package\",\"identity\":{{\"id\":\"{s}\",\"revision\":\"r1\"}},\"contracts\":[{{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{{\"name\":\"read\"}}]}}],\"artifacts\":[{s}],\"entrypoints\":[{s}]}}", .{ id, artifacts, entrypoints });
    try writeFile(try printZ(a, "{s}/plugin.json", .{dir}), manifest);
}
/// Resolves `request` and expects the entrypoint `name` with its artifact under `dir`/bin.
fn expectEntrypoint(a: std.mem.Allocator, store: *const Store, request: EntrypointRequest, dir: []const u8, name: []const u8, artifact: []const u8) !void {
    var out = try store.resolveEntrypoint(request);
    defer out.deinit();
    const want = try std.fmt.allocPrint(a, "{{\"name\":\"{s}\",\"artifact\":\"{s}\",\"path\":\"{s}/bin/{s}\",\"digest\":\"{s}\"}}", .{ name, artifact, dir, artifact, request.reviewed_digest });
    try std.testing.expectEqualStrings(want, out.bytes());
}
test "the package store resolves the entrypoint of a reviewed package for a platform" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    var template = "/tmp/ext-zig-store-XXXXXX".*;
    const base = std.mem.span(libc.mkdtemp(&template) orelse return error.SkipZigTest);
    const cleanup = try printZ(a, "rm -rf '{s}'", .{base});
    defer _ = libc.system(cleanup.ptr);
    const root = try printZ(a, "{s}/store", .{base});
    var store = try Store.init(root, .{});
    defer store.deinit();
    const source = try printZ(a, "{s}/source", .{base});
    try writeRunnable(a, source, "example/run");
    var installed = try store.install(source, .{});
    installed.deinit();
    const dir = try printZ(a, "{s}/example%2frun", .{root});
    const reviewed = try printZ(a, "{s}", .{hexDigest(try directoryDigest(dir))});
    const request: EntrypointRequest = .{ .id = "example/run", .contract = "example", .version = "v1", .protocol = "example/v1", .reviewed_digest = reviewed };

    // the platform decides: a name or an artifact for another one is never chosen, and an
    // entrypoint named for this operating system with an artifact for it outscores the rest
    var linux_arm = request;
    linux_arm.os = "linux";
    linux_arm.arch = "arm64";
    try expectEntrypoint(a, &store, linux_arm, dir, "main.linux", "linux");
    var linux_x86 = request;
    linux_x86.os = "linux";
    linux_x86.arch = "amd64";
    try expectEntrypoint(a, &store, linux_x86, dir, "main.linux", "linux");
    var mac = request;
    mac.os = "darwin";
    mac.arch = "arm64";
    try expectEntrypoint(a, &store, mac, dir, "main.darwin", "mac");
    var windows = request;
    windows.os = "windows";
    windows.arch = "amd64";
    try expectEntrypoint(a, &store, windows, dir, "main", "generic");

    // a platform left out is the one the engine was built for
    var own = try store.resolveEntrypoint(request);
    try std.testing.expect(std.mem.endsWith(u8, own.bytes(), (try printZ(a, ",\"digest\":\"{s}\"}}", .{reviewed}))));
    own.deinit();

    // nothing is chosen without the digest the caller reviewed
    var unreviewed = linux_arm;
    unreviewed.reviewed_digest = "";
    try std.testing.expectError(error.Denied, store.resolveEntrypoint(unreviewed));
    unreviewed.reviewed_digest = "wrong";
    try std.testing.expectError(error.Denied, store.resolveEntrypoint(unreviewed));

    // what the package does not serve is unsupported
    var other = request;
    other.contract = "different";
    try std.testing.expectError(error.Unsupported, store.resolveEntrypoint(other));
    other = request;
    other.version = "v2";
    try std.testing.expectError(error.Unsupported, store.resolveEntrypoint(other));
    other = request;
    other.protocol = "none/v1";
    try std.testing.expectError(error.Unsupported, store.resolveEntrypoint(other));

    // an id that is not installed or not valid
    other = request;
    other.id = "example/absent";
    try std.testing.expectError(error.NotFound, store.resolveEntrypoint(other));
    other.id = "../bad";
    try std.testing.expectError(error.Invalid, store.resolveEntrypoint(other));

    // a package changed behind the store's back is read first, so it is never chosen
    try writeFile(try printZ(a, "{s}/bin/linux", .{dir}), "tampered");
    try std.testing.expectError(error.Mismatch, store.resolveEntrypoint(linux_arm));
}
test "a layered view serves the highest root and never writes" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    var template = "/tmp/ext-zig-store-XXXXXX".*;
    const base = std.mem.span(libc.mkdtemp(&template) orelse return error.SkipZigTest);
    const cleanup = try printZ(a, "rm -rf '{s}'", .{base});
    defer _ = libc.system(cleanup.ptr);
    const high = try printZ(a, "{s}/user", .{base});
    const low = try printZ(a, "{s}/system", .{base});
    const absent = try printZ(a, "{s}/absent", .{base});
    var top = try Store.init(high, .{});
    defer top.deinit();
    var bottom = try Store.init(low, .{});
    defer bottom.deinit();
    const s1 = try printZ(a, "{s}/s1", .{base});
    try writePackage(a, s1, "example/a", "r1", "example.read", "high");
    const s2 = try printZ(a, "{s}/s2", .{base});
    try writePackage(a, s2, "example/a", "r1", "example.read", "low");
    const s3 = try printZ(a, "{s}/s3", .{base});
    try writePackage(a, s3, "example/c", "r1", "example.read", "cee");
    var winner = try top.install(s1, .{});
    defer winner.deinit();
    var shadowed = try bottom.install(s2, .{});
    shadowed.deinit();
    var lone = try bottom.install(s3, .{});
    defer lone.deinit();

    const roots = [_][*:0]const u8{ high.ptr, low.ptr, absent.ptr };
    var view = try Layered.init(&roots, .{});
    defer view.deinit();

    var served = try view.load("example/a");
    try std.testing.expectEqualStrings(winner.bytes(), served.manifest.bytes());
    try std.testing.expectEqual(@as(usize, 0), served.layer);
    served.manifest.deinit();
    served = try view.load("example/c");
    try std.testing.expectEqualStrings(lone.bytes(), served.manifest.bytes());
    try std.testing.expectEqual(@as(usize, 1), served.layer);
    served.manifest.deinit();
    try std.testing.expectError(error.NotFound, view.load("example/none"));
    try std.testing.expectError(error.Invalid, view.load("../bad"));
    var report = try view.list();
    try std.testing.expect(std.mem.indexOf(u8, report.bytes(), (try printZ(a, "\"id\":\"example/a\",\"directory\":\"{s}/example%2fa\",\"layer\":0", .{high}))) != null);
    try std.testing.expect(std.mem.indexOf(u8, report.bytes(), (try printZ(a, "\"id\":\"example/c\",\"directory\":\"{s}/example%2fc\",\"layer\":1", .{low}))) != null);
    // one line for the id, from the root that serves it, not one per copy
    const line = "\"id\":\"example/a\",\"directory\"";
    const first_line = std.mem.indexOf(u8, report.bytes(), line) orelse return error.TestUnexpectedResult;
    try std.testing.expect(std.mem.indexOf(u8, report.bytes()[first_line + line.len ..], line) == null);
    report.deinit();
    // the view made no root: creating it still works
    try std.testing.expectEqual(@as(c_int, 0), libc.mkdir(absent.ptr, 0o700));

    // a shadowed copy is never read
    try writeFile(try printZ(a, "{s}/example%2fa/src/main.py", .{low}), "tampered");
    served = try view.load("example/a");
    served.manifest.deinit();
    report = try view.list();
    report.deinit();

    // a damaged winner fails closed instead of falling back to the copy below
    try writeFile(try printZ(a, "{s}/example%2fa/src/main.py", .{high}), "tampered");
    try std.testing.expectError(error.Mismatch, view.load("example/a"));
    try std.testing.expectError(error.Mismatch, view.list());
    report = try view.verify();
    try std.testing.expect(std.mem.indexOf(u8, report.bytes(), (try printZ(a, "\"id\":\"example/a\",\"directory\":\"{s}/example%2fa\",\"layer\":0,\"status\":{d}", .{ high, ffi.EXT_PLEDGE_MISMATCH }))) != null);
    report.deinit();
    report = try view.listUnverified();
    try std.testing.expect(std.mem.indexOf(u8, report.bytes(), "\"problems\":[]}") != null);
    report.deinit();
}
test "a layered view refuses what is not a set of roots" {
    const one: [*:0]const u8 = "/tmp/ext-zig-layered-one";
    const spelled: [*:0]const u8 = "/tmp/ext-zig-layered-one/./";
    const none = [_][*:0]const u8{};
    try std.testing.expectError(error.Invalid, Layered.init(&none, .{}));
    try std.testing.expectError(error.Invalid, Layered.init(&[_][*:0]const u8{""}, .{}));
    try std.testing.expectError(error.Invalid, Layered.init(&[_][*:0]const u8{ one, one }, .{}));
    try std.testing.expectError(error.Invalid, Layered.init(&[_][*:0]const u8{ one, spelled }, .{}));
}
test "the package store bounds an artifact" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    var template = "/tmp/ext-zig-store-XXXXXX".*;
    const base = std.mem.span(libc.mkdtemp(&template) orelse return error.SkipZigTest);
    const cleanup = try printZ(a, "rm -rf '{s}'", .{base});
    defer _ = libc.system(cleanup.ptr);
    var store = try Store.init(try printZ(a, "{s}/store", .{base}), .{ .max_artifact_bytes = 2 });
    defer store.deinit();
    const dir = try printZ(a, "{s}/s", .{base});
    try writePackage(a, dir, "example/f", "r1", "example.read", "three bytes");
    try std.testing.expectError(error.Invalid, store.install(dir, .{}));
    try std.testing.expectError(error.Invalid, Store.init("", .{}));
}

test {
    _ = @import("stream_tests.zig");
    _ = download;
}

// The guest registry: the shared cases (lib/pledge/testdata/v1/registry-cases.json,
// EXT_REGISTRY_CASES) against the C engine's relay guest (lib/pledge/tests/registry.c,
// EXT_REGISTRY_TEST_GUEST), started as `<guest> --guest <cases> <name>`.
const Deny = struct {
    deny: bool = false,
    fn forward(user: ?*anyopaque, _: [*c]const u8, _: usize) callconv(.c) i32 {
        return if (@as(*const Deny, @ptrCast(@alignCast(user))).deny) 1 else 0;
    }
    fn reverse(user: ?*anyopaque, _: [*c]const ffi.ext_pledge_call_options, _: [*c]const u8, _: usize) callconv(.c) i32 {
        return if (@as(*const Deny, @ptrCast(@alignCast(user))).deny) 1 else 0;
    }
};
/// The relay guest's descriptor, as the fixture's guest.about describes it.
fn relayDescriptor(a: std.mem.Allocator, cases: std.json.Value, name: []const u8) ![]u8 {
    const reverse = cases.object.get("guest").?.object.get("reverse").?.object;
    var ops: std.ArrayList(u8) = .empty;
    for (reverse.get("operations").?.array.items, 0..) |op, i| {
        try ops.appendSlice(a, try std.fmt.allocPrint(a, "{s}{{\"name\":\"{s}\"}}", .{ if (i == 0) "" else ",", op.string }));
    }
    return std.fmt.allocPrint(a, "{{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{{\"id\":\"registry/{s}\",\"revision\":\"r1\",\"version\":\"1.0.0\"}},\"contracts\":[{{\"name\":\"{s}\",\"version\":\"v1\",\"operations\":[{{\"name\":\"echo\"}},{{\"name\":\"fail\"}},{{\"name\":\"slow\"}},{{\"name\":\"relay\"}}]}}],\"reverse\":[{{\"name\":\"{s}\",\"version\":\"{s}\",\"operations\":[{s}]}}]}}", .{ name, cases.object.get("guests").?.object.get(name).?.string, reverse.get("name").?.string, reverse.get("version").?.string, ops.items });
}
fn jsonText(a: std.mem.Allocator, v: std.json.Value) ![]const u8 {
    var out: std.Io.Writer.Allocating = .init(a);
    try std.json.Stringify.value(v, .{}, &out.writer);
    return out.written();
}
fn sameJson(x: std.json.Value, y: std.json.Value) bool {
    switch (x) {
        .object => |o| {
            if (y != .object or y.object.count() != o.count()) return false;
            var it = o.iterator();
            while (it.next()) |e| {
                const other = y.object.get(e.key_ptr.*) orelse return false;
                if (!sameJson(e.value_ptr.*, other)) return false;
            }
            return true;
        },
        .array => |items| {
            if (y != .array or y.array.items.len != items.items.len) return false;
            for (items.items, y.array.items) |p, q| if (!sameJson(p, q)) return false;
            return true;
        },
        .string => |t| return y == .string and std.mem.eql(u8, t, y.string),
        .integer => |n| return (y == .integer and y.integer == n) or (y == .float and y.float == @as(f64, @floatFromInt(n))),
        .float => |f| return (y == .float and y.float == f) or (y == .integer and @as(f64, @floatFromInt(y.integer)) == f),
        .bool => |b| return y == .bool and y.bool == b,
        .null => return y == .null,
        .number_string => |t| return y == .number_string and std.mem.eql(u8, t, y.number_string),
    }
}
fn listed(v: ?std.json.Value, name: []const u8) bool {
    const list = v orelse return false;
    for (list.array.items) |item| if (std.mem.eql(u8, item.string, name)) return true;
    return false;
}
test "the guest registry answers the shared cases" {
    const guest = environment("EXT_REGISTRY_TEST_GUEST") orelse return error.SkipZigTest;
    const cases_path = environment("EXT_REGISTRY_CASES") orelse return error.SkipZigTest;
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    var buffer: [65536]u8 = undefined;
    const parsed = try std.json.parseFromSlice(std.json.Value, a, try readFile(cases_path, &buffer), .{});
    const cases = parsed.value;
    const guests = cases.object.get("guests").?.object;
    var failures: usize = 0;
    for (cases.object.get("cases").?.array.items) |case| {
        const name = case.object.get("name").?.string;
        var registry = try Registry.init();
        var hosts: [8]Host = undefined;
        var denies: [8][2]Deny = undefined;
        var names: [8][]const u8 = undefined;
        var contracts: [8][:0]const u8 = undefined;
        var count: usize = 0;
        var it = guests.iterator();
        while (it.next()) |g| : (count += 1) {
            names[count] = g.key_ptr.*;
            contracts[count] = try a.dupeSentinel(u8, g.value_ptr.*.string, 0);
            denies[count] = .{ .{ .deny = listed(case.object.get("forwardDeny"), names[count]) }, .{ .deny = listed(case.object.get("reverseDeny"), names[count]) } };
            const args = [_][*:0]const u8{ "--guest", cases_path.ptr, (try a.dupeSentinel(u8, names[count], 0)).ptr };
            hosts[count] = try Host.init(.{ .executable = guest, .arguments = &args }, try relayDescriptor(a, cases, names[count]), .{ .verify = allow, .authorize = Deny.forward, .user = &denies[count][0] });
            try registry.attach(&hosts[count], .{ .authorize = Deny.reverse, .user = &denies[count][1] });
            try hosts[count].start(.{});
            try registry.register(contracts[count], "v1", &hosts[count]);
        }
        for (cases.object.get("edges").?.array.items) |e| {
            const end = struct {
                fn of(al: std.mem.Allocator, v: std.json.Value) !RegistryEnd {
                    return .{ .name = try al.dupeSentinel(u8, v.object.get("name").?.string, 0), .version = try al.dupeSentinel(u8, v.object.get("version").?.string, 0), .operation = try al.dupeSentinel(u8, v.object.get("operation").?.string, 0) };
                }
            };
            try registry.route(try end.of(a, e.object.get("from").?), try end.of(a, e.object.get("to").?));
        }
        for (case.object.get("steps").?.array.items, 0..) |step, i| {
            const who = (step.object.get("call") orelse step.object.get("unregister").?).string;
            var at: usize = 0;
            while (!std.mem.eql(u8, names[at], who)) at += 1;
            if (step.object.get("unregister") != null) {
                try registry.unregister(contracts[at], "v1");
                continue;
            }
            const payload = if (step.object.get("payload")) |p| try jsonText(a, p) else "null";
            const request = try std.fmt.allocPrint(a, "{{\"contract\":{{\"name\":\"{s}\",\"version\":\"v1\"}},\"operation\":\"{s}\",\"payload\":{s}}}", .{ contracts[at], step.object.get("operation").?.string, payload });
            const timeout: u32 = if (step.object.get("timeoutMs")) |t| @intCast(t.integer) else 5000;
            var reply = try hosts[at].call(request, .{ .timeout_ms = timeout });
            defer reply.deinit();
            const response = try std.json.parseFromSlice(std.json.Value, a, reply.bytes(), .{});
            const got = response.value.object.get("payload") orelse std.json.Value.null;
            const ok = if (step.object.get("result")) |want| sameJson(got, want) else blk: {
                const err = if (got == .object) got.object.get("error") else null;
                const code = if (err) |e| (if (e.object.get("code")) |c| c.string else "") else "";
                break :blk listed(step.object.get("resultError"), code);
            };
            if (!ok) {
                std.debug.print("registry case {s} step {d}: got {s}\n", .{ name, i, reply.bytes() });
                failures += 1;
            }
        }
        for (hosts[0..count], contracts[0..count]) |*h, c| {
            h.close();
            registry.unregister(c, "v1") catch {};
            h.deinit();
        }
        registry.deinit();
    }
    try std.testing.expectEqual(@as(usize, 0), failures);
}
test "the guest registry refuses what it cannot route" {
    const guest = environment("EXT_REGISTRY_TEST_GUEST") orelse return error.SkipZigTest;
    const cases_path = environment("EXT_REGISTRY_CASES") orelse return error.SkipZigTest;
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    var buffer: [65536]u8 = undefined;
    const parsed = try std.json.parseFromSlice(std.json.Value, a, try readFile(cases_path, &buffer), .{});
    var registry = try Registry.init();
    defer registry.deinit();
    var allowed: Deny = .{};
    const args = [_][*:0]const u8{ "--guest", cases_path.ptr, "b" };
    var b = try Host.init(.{ .executable = guest, .arguments = &args }, try relayDescriptor(a, parsed.value, "b"), .{ .verify = allow, .authorize = Deny.forward, .user = &allowed });
    defer b.deinit();
    try registry.attach(&b, .{ .authorize = Deny.reverse, .user = &allowed });
    try b.start(.{});
    // attach is ext_pledge_host_set_services: before start only.
    try std.testing.expectError(error.Invalid, registry.attach(&b, .{ .authorize = Deny.reverse, .user = &allowed }));
    try std.testing.expectError(error.Invalid, registry.register("Not A Name", "v1", &b));
    try std.testing.expectError(error.Unsupported, registry.register("registry.other", "v1", &b));
    try registry.register("registry.b", "v1", &b);
    try std.testing.expectError(error.Exists, registry.register("registry.b", "v1", &b));
    const from: RegistryEnd = .{ .name = "registry.ask", .version = "v1", .operation = "echo-b" };
    const to: RegistryEnd = .{ .name = "registry.b", .version = "v1", .operation = "echo" };
    try registry.route(from, to);
    try std.testing.expectError(error.Exists, registry.route(from, to));
    try std.testing.expectError(error.Invalid, registry.route(.{ .name = "registry.ask", .version = "v1", .operation = "other" }, .{ .name = "registry.b", .version = "v1", .operation = "Bad Name" }));
    try std.testing.expectError(error.NotFound, registry.unregister("registry.x", "v1"));
    try registry.unregister("registry.b", "v1");
}
