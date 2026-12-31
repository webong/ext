// Event streams (ext.stream/v2, docs/adr-event-streams.md): streams of numbered items that are kept
// until the host acknowledges them, so neither a slow host nor a lost answer loses one, and that take
// input and a stop from the host. The rules are the C engine's (lib/pledge/src/event_streams.c).
//
// The work of a stream is a type with these declarations; each stream's runs on a thread of its own:
//
//     const Tail = struct {
//         path: []const u8,
//         // Checks the parameters. Whatever a allocates lives as long as the work. A public error
//         // (ctx.fail) reaches the host.
//         pub fn open(ctx: *Context, a: Allocator, parameters: Value) !Tail
//         // Runs until it returns; stream.write waits while the host is behind.
//         pub fn run(self: *Tail, stream: *Stream) !void
//         // Optional: the host stopped or closed the stream, for work that waits in something else. It
//         // runs on the thread that serves the host, perhaps while run does, and returns promptly.
//         pub fn stop(self: *Tail) void
//         // Optional: the work has ended and the host has closed the stream.
//         pub fn deinit(self: *Tail) void
//     };
//
// The descriptor lists the contract's five operations and, under reverse, ready of
// ext.stream.signal/v2: the guest tells the host at once when a stream has something. The C ABI carries
// no signals, and the host waits in the guest instead.
const std = @import("std");
const builtin = @import("builtin");
const w = @import("wire.zig");
const f = @import("frames.zig");
const author = @import("author.zig");
const ffi = @import("ffi");
const A = w.Allocator;

// A stream's work needs a thread, which WASI has none of.
pub const supported = builtin.os.tag != .wasi;
pub const contract: w.Ref = .{ .name = "ext.stream", .version = "v2" };
pub const signal: w.Ref = .{ .name = "ext.stream.signal", .version = "v2" };
const ready_operation = [_]w.Operation{.{ .name = "ready" }};
const forever = std.math.maxInt(u32);

pub const Options = struct {
    // The streams open at once, 1 to 1024. A finished one counts until the host closes it.
    capacity: u32 = 16,
    // The items one stream keeps for the host; at the limit its work waits.
    max_items: u32 = 1024,
    // The inputs one stream keeps for its work; beyond them the host is told busy.
    max_inputs: u32 = 64,
    // The bytes of the items, and of the inputs, that one stream keeps; at least 1 MiB.
    max_bytes: usize = 4 << 20,
    // What the streams outlive.
    lifetime: enum { session, process, durable } = .session,
    // The subject a call acts for, from what the host vouches for, at most 256 bytes; only the scope
    // that opened a stream reaches it. Without one, every call is the one host's.
    scope: ?*const fn (*author.Context, w.Request) anyerror![]const u8 = null,
};

// The work's side of one stream, valid until run returns and usable from any thread until then.
pub const Stream = struct {
    raw: *ffi.ext_pledge_event_stream,
    allocator: A,
    remote: ?w.RemoteError = null,

    pub fn id(self: *const Stream) []const u8 {
        return std.mem.span(ffi.ext_pledge_event_stream_id(self.raw));
    }
    // Adds one item: any JSON value of at most 1 MiB and 60 levels (error.Invalid otherwise). While the
    // stream keeps as many items as it may, this waits for the host to acknowledge some, so the work
    // slows to the host's pace. A stopped stream may still be written to. error.Closed says that nobody
    // will read it: return.
    pub fn write(self: *Stream, value: anytype) !void {
        return self.writeTimeout(value, forever);
    }
    // As write, waiting at most timeout_ms: then error.Full, with nothing added.
    pub fn writeTimeout(self: *Stream, value: anytype, timeout_ms: u32) !void {
        const json = try std.json.Stringify.valueAlloc(self.allocator, value, .{});
        defer self.allocator.free(json);
        return switch (ffi.ext_pledge_event_stream_write(self.raw, json.ptr, json.len, timeout_ms)) {
            ffi.EXT_PLEDGE_OK => {},
            ffi.EXT_PLEDGE_CLOSED => error.Closed,
            ffi.EXT_PLEDGE_CAPACITY => error.Full,
            ffi.EXT_PLEDGE_NOMEM => error.OutOfMemory,
            else => error.Invalid,
        };
    }
    // Takes the next value the host sent, waiting for one. error.Stopped when none is left and the host
    // asked the work to stop, error.Closed after a close. The value lives in a.
    pub fn input(self: *Stream, a: A) !w.Value {
        return self.inputTimeout(a, forever);
    }
    // As input, waiting at most timeout_ms: then error.Empty.
    pub fn inputTimeout(self: *Stream, a: A, timeout_ms: u32) !w.Value {
        var out: ffi.ext_pledge_buffer = .{ .data = null, .len = 0 };
        defer ffi.ext_pledge_buffer_free(&out);
        return switch (ffi.ext_pledge_event_stream_input(self.raw, timeout_ms, &out)) {
            ffi.EXT_PLEDGE_OK => w.decode(a, out.data[0..out.len]),
            ffi.EXT_PLEDGE_CLOSED => error.Closed,
            ffi.EXT_PLEDGE_CANCELED => error.Stopped,
            ffi.EXT_PLEDGE_TIMEOUT => error.Empty,
            else => error.OutOfMemory,
        };
    }
    // Whether the host stopped or closed the stream.
    pub fn stopping(self: *const Stream) bool {
        return ffi.ext_pledge_event_stream_stopping(self.raw) != 0;
    }
    // Ends the work with an error the host sees: return stream.fail(...) from run. Of any other error the
    // host sees only that the work failed.
    pub fn fail(self: *Stream, remote: w.RemoteError) error{Public} {
        self.remote = remote;
        return error.Public;
    }
};

// Counts the streams that finished, for the tests to wait on.
pub var finished: std.atomic.Value(usize) = .init(0);

// A guest's event streams whose work is Work. It must outlive the guest it is registered with. The
// allocator is used from every stream's thread.
pub fn EventStreams(comptime Work: type) type {
    return struct {
        const Self = @This();
        const Job = struct { set: *Self, arena: std.heap.ArenaAllocator, work: Work };
        const Opening = struct { ctx: *author.Context, failure: ?anyerror = null };
        allocator: A,
        options: Options,
        raw: *ffi.ext_pledge_event_streams,
        mutex: std.atomic.Mutex = .unlocked,
        outlet: ?*f.Outlet = null, // the session that asked last is the one to signal

        // error.Unsupported in WASI, error.Invalid for a bound out of range.
        pub fn init(a: A, options: Options) !*Self {
            if (comptime !supported) return error.Unsupported;
            if (options.max_items == 0 or options.max_inputs == 0 or options.max_bytes == 0) return error.Invalid;
            const self = try a.create(Self);
            errdefer a.destroy(self);
            self.* = .{ .allocator = a, .options = options, .raw = undefined };
            const o: ffi.ext_pledge_event_stream_options = .{
                .struct_size = @sizeOf(ffi.ext_pledge_event_stream_options),
                .capacity = options.capacity,
                .max_items = options.max_items,
                .max_inputs = options.max_inputs,
                .max_bytes = options.max_bytes,
                .lifetime = @tagName(options.lifetime).ptr,
                .user = self,
                .open = begin,
                .read = null,
                .stop = if (@hasDecl(Work, "stop")) stop else null,
                .release = release,
                .ready = ready,
            };
            var raw: ?*ffi.ext_pledge_event_streams = null;
            switch (ffi.ext_pledge_event_streams_create(&o, &raw)) {
                ffi.EXT_PLEDGE_OK => {},
                ffi.EXT_PLEDGE_NOMEM => return error.OutOfMemory,
                else => return error.Invalid,
            }
            self.raw = raw.?;
            return self;
        }
        // Closes every stream, which stops the work, and waits up to timeout_ms for it to end. After
        // error.Draining some still runs and nothing is freed: call it again, or leave it.
        pub fn deinit(self: *Self, timeout_ms: u32) error{Draining}!void {
            _ = ffi.ext_pledge_event_streams_close(self.raw);
            const end = w.now() + @as(i128, timeout_ms) * 1_000_000;
            while (ffi.ext_pledge_event_streams_destroy(self.raw) != ffi.EXT_PLEDGE_OK) {
                if (w.now() >= end) return error.Draining;
                w.sleepMillisecond();
            }
            if (self.outlet) |o| o.release();
            self.allocator.destroy(self);
        }
        // Adds the contract's operations to the registry, and its signal to what the guest may call.
        pub fn register(self: *Self, registry: *author.Registry) !void {
            for ([_][]const u8{ "open", "read", "send", "stop", "close" }) |name| try registry.registerRaw(contract, .{ .name = name }, handle, self);
            try registry.declareReverse(signal, &ready_operation);
        }

        fn handle(user: ?*anyopaque, ctx: *author.Context, r: w.Request, a: A) !w.Value {
            const self: *Self = @ptrCast(@alignCast(user.?));
            const scope = if (self.options.scope) |of| try of(ctx, r) else "host";
            const payload = try w.encode(a, r.payload);
            const operation = try a.dupeSentinel(u8, r.operation, 0);
            if (ctx.link) |link| if (link.outlet) |outlet| self.adopt(outlet);
            var opening: Opening = .{ .ctx = ctx };
            const left = @divFloor(ctx.deadline - w.now(), 1_000_000);
            const o: ffi.ext_pledge_call_options = .{ .struct_size = @sizeOf(ffi.ext_pledge_call_options), .timeout_ms = @intCast(std.math.clamp(left, 1, 30_000)), .cancel = null, .value = &opening };
            var out: ffi.ext_pledge_buffer = .{ .data = null, .len = 0 };
            defer ffi.ext_pledge_buffer_free(&out);
            const status = ffi.ext_pledge_event_streams_call(self.raw, scope.ptr, scope.len, operation.ptr, payload.ptr, payload.len, &o, &out);
            if (status == ffi.EXT_PLEDGE_OK) return w.decode(a, out.data[0..out.len]);
            if (opening.failure) |failure| return failure;
            if (status == ffi.EXT_PLEDGE_NOMEM) return error.OutOfMemory;
            if (status == ffi.EXT_PLEDGE_CLOSED) return ctx.fail(.{ .code = "closed", .message = "the guest is closing" });
            const code = ffi.ext_pledge_event_stream_error(status) orelse return error.Failed;
            return ctx.fail(.{ .code = std.mem.span(code), .message = switch (status) {
                ffi.EXT_PLEDGE_DENIED => "stream access denied",
                ffi.EXT_PLEDGE_NOT_FOUND => "no such stream",
                ffi.EXT_PLEDGE_SEQUENCE => "the position is forgotten, or the work has ended",
                ffi.EXT_PLEDGE_CAPACITY => "too many streams are open, or the stream's input is full",
                else => "invalid stream request",
            } });
        }
        fn adopt(self: *Self, outlet: *f.Outlet) void {
            w.lock(&self.mutex);
            defer self.mutex.unlock();
            if (self.outlet == outlet) return;
            if (self.outlet) |old| old.release();
            self.outlet = outlet.retain();
        }

        // The engine's callbacks.
        fn begin(user: ?*anyopaque, o: [*c]const ffi.ext_pledge_call_options, parameters: [*c]const u8, len: usize, raw: ?*ffi.ext_pledge_event_stream, work: [*c]?*anyopaque) callconv(.c) ffi.ext_pledge_status {
            const self: *Self = @ptrCast(@alignCast(user.?));
            const opening: *Opening = @ptrCast(@alignCast(o.*.value.?));
            work.* = self.start(opening.ctx, parameters[0..len], raw.?) catch |failure| {
                opening.failure = failure;
                return ffi.EXT_PLEDGE_IO;
            };
            return ffi.EXT_PLEDGE_OK;
        }
        fn start(self: *Self, ctx: *author.Context, parameters: []const u8, raw: *ffi.ext_pledge_event_stream) !*Job {
            const job = try self.allocator.create(Job);
            errdefer self.allocator.destroy(job);
            job.set = self;
            job.arena = .init(self.allocator);
            errdefer job.arena.deinit();
            const a = job.arena.allocator();
            job.work = try Work.open(ctx, a, try w.decode(a, parameters));
            errdefer if (@hasDecl(Work, "deinit")) job.work.deinit();
            const thread = try std.Thread.spawn(.{}, run, .{ job, raw });
            thread.detach(); // the engine knows when its work has ended
            return job;
        }
        // Once finish is called the job and the set may be gone.
        fn run(job: *Job, raw: *ffi.ext_pledge_event_stream) void {
            var stream: Stream = .{ .raw = raw, .allocator = job.set.allocator };
            var code: [65]u8 = undefined;
            var message: [4097]u8 = undefined;
            const failed: [2][*:0]const u8 = .{ "failed", "the stream's work failed" };
            if (@as(anyerror!void, job.work.run(&stream))) {
                _ = ffi.ext_pledge_event_stream_finish(raw, null, null);
            } else |failure| switch (failure) {
                error.Closed, error.Stopped => _ = ffi.ext_pledge_event_stream_finish(raw, null, null),
                else => {
                    var said: [2][*:0]const u8 = failed;
                    if (failure == error.Public) if (stream.remote) |remote| if (remote.code.len < code.len and remote.message.len < message.len) {
                        said = .{ terminated(&code, remote.code), terminated(&message, remote.message) };
                    };
                    // An error the wire would refuse must not spoil the read that carries it.
                    if (ffi.ext_pledge_event_stream_finish(raw, said[0], said[1]) == ffi.EXT_PLEDGE_INVALID) _ = ffi.ext_pledge_event_stream_finish(raw, failed[0], failed[1]);
                },
            }
            if (builtin.is_test) _ = finished.fetchAdd(1, .release);
        }
        fn terminated(buffer: []u8, text: []const u8) [*:0]const u8 {
            @memcpy(buffer[0..text.len], text);
            buffer[text.len] = 0;
            return @ptrCast(buffer.ptr);
        }
        fn stop(_: ?*anyopaque, work: ?*anyopaque) callconv(.c) void {
            const job: *Job = @ptrCast(@alignCast(work.?));
            job.work.stop();
        }
        fn release(user: ?*anyopaque, work: ?*anyopaque) callconv(.c) void {
            const self: *Self = @ptrCast(@alignCast(user.?));
            const job: *Job = @ptrCast(@alignCast(work.?));
            if (@hasDecl(Work, "deinit")) job.work.deinit();
            job.arena.deinit();
            self.allocator.destroy(job);
        }
        // A hint: when it is lost, the host asks on its timer.
        fn ready(user: ?*anyopaque, id: [*c]const u8) callconv(.c) void {
            const self: *Self = @ptrCast(@alignCast(user.?));
            w.lock(&self.mutex);
            const outlet = if (self.outlet) |o| o.retain() else null;
            self.mutex.unlock();
            const to = outlet orelse return;
            defer to.release();
            var payload: [64]u8 = undefined;
            const text = std.fmt.bufPrint(&payload, "{{\"id\":\"{s}\"}}", .{std.mem.span(id)}) catch return;
            to.signal(self.allocator, signal, "ready", text) catch {};
        }
    };
}
