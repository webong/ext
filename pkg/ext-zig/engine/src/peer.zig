//! Owned handles for the described native live-peer interface.
const std = @import("std");
const engine = @import("root.zig");
const ffi = engine.ffi;

pub const Peer = struct {
    handle: u64,

    /// Owns a JSON reply allocated by the described interface.
    pub const Reply = struct {
        data: [*c]u8 = null,
        len: usize = 0,

        pub fn bytes(self: *const Reply) []const u8 {
            return if (self.len == 0) &.{} else self.data[0..self.len];
        }

        pub fn deinit(self: *Reply) void {
            ffi.ext_plugin_free(self.data);
            self.* = .{};
        }
    };

    /// Opens a JSON configuration with `"object":"peer"` and its mode-specific fields.
    pub fn init(configuration: []const u8) engine.Error!Peer {
        var handle: u64 = 0;
        try engine.check(ffi.ext_plugin_open(configuration.ptr, configuration.len, &handle));
        return .{ .handle = handle };
    }

    /// Starts a publication (input `{}`) or a client or directory operation.
    pub fn start(self: *const Peer, input: []const u8) engine.Error!void {
        var reply = try self.call("start", input);
        reply.deinit();
    }

    pub fn status(self: *const Peer) engine.Error!Reply {
        return self.call("status", "{}");
    }

    /// Polls for a bounded batch of native host events.
    pub fn events(self: *const Peer, timeout_ms: u32, max: u32) engine.Error!Reply {
        var buf: [64]u8 = undefined;
        const input = std.fmt.bufPrint(&buf, "{{\"timeout_ms\":{d},\"max\":{d}}}", .{
            timeout_ms, max,
        }) catch unreachable;
        return self.call("events", input);
    }

    /// Answers a pending event ticket with a result payload or public error.
    /// A null payload approves a review or renewal event.
    pub fn answer(self: *const Peer, response: []const u8) engine.Error!void {
        var reply = try self.call("answer", response);
        reply.deinit();
    }

    /// Requests shutdown. Keep answering events until the object is closed
    /// for orderly withdrawal, then release the handle with `close`.
    pub fn stop(self: *const Peer) engine.Error!void {
        var reply = try self.call("stop", "{}");
        reply.deinit();
    }

    pub fn close(self: *Peer) engine.Error!void {
        const handle = self.handle;
        self.handle = 0;
        if (handle != 0) try engine.check(ffi.ext_plugin_close(handle));
    }

    pub fn deinit(self: *Peer) void {
        self.close() catch {};
    }

    fn call(self: *const Peer, operation: [:0]const u8, input: []const u8) engine.Error!Reply {
        if (self.handle == 0) return error.Closed;
        var reply: Reply = .{};
        errdefer reply.deinit();
        try engine.check(ffi.ext_plugin_call(self.handle, operation.ptr, input.ptr, input.len, &reply.data, &reply.len));
        return reply;
    }
};
