//! Binding adapter for the shared peer conformance controller.
const std = @import("std");
const engine = @import("ext_plugin_engine");
const Allocator = std.mem.Allocator;
const Value = std.json.Value;
const Peers = std.StringHashMapUnmanaged(engine.Peer);
const Method = enum { open, start, status, events, answer, stop, close };

fn text(value: Value) ![]const u8 {
    return if (value == .string) value.string else error.Invalid;
}

fn number(value: Value, key: []const u8) !u32 {
    const found = value.object.get(key) orelse return 0;
    if (found != .integer) return error.Invalid;
    return std.math.cast(u32, found.integer) orelse error.Invalid;
}

fn dispatch(gpa: Allocator, a: Allocator, peers: *Peers, line: []const u8) !?engine.Peer.Reply {
    const request = std.json.parseFromSliceLeaky(Value, a, line, .{}) catch return error.Invalid;
    if (request != .object) return error.Invalid;
    const name = try text(request.object.get("name") orelse return error.Invalid);
    const method = std.meta.stringToEnum(Method, try text(request.object.get("method") orelse return error.Invalid)) orelse
        return error.Invalid;
    var input = request.object.get("input") orelse Value{ .object = .empty };
    if (input != .object) return error.Invalid;
    if (method == .open) {
        if (peers.contains(name)) return error.Exists;
        try input.object.put(a, "object", .{ .string = "peer" });
        var peer = try engine.Peer.init(try std.json.Stringify.valueAlloc(a, input, .{}));
        errdefer peer.deinit();
        const owned = try gpa.dupe(u8, name);
        errdefer gpa.free(owned);
        try peers.put(gpa, owned, peer);
        return null;
    }
    if (method == .close) {
        var removed = peers.fetchRemove(name) orelse return error.NotFound;
        defer gpa.free(removed.key);
        try removed.value.close();
        return null;
    }
    const peer = peers.getPtr(name) orelse return error.NotFound;
    switch (method) {
        .open, .close => unreachable,
        .start => try peer.start(try std.json.Stringify.valueAlloc(a, input, .{})),
        .status => return try peer.status(),
        .events => return try peer.events(try number(input, "timeout_ms"), try number(input, "max")),
        .answer => try peer.answer(try std.json.Stringify.valueAlloc(a, input, .{})),
        .stop => try peer.stop(),
    }
    return null;
}

fn statusName(a: Allocator, err: anyerror) ![]const u8 {
    switch (err) {
        error.IO => return "io",
        error.UnknownStatus => return "unknown",
        else => {},
    }
    var code: std.ArrayList(u8) = .empty;
    for (@errorName(err), 0..) |byte, index| {
        if (index > 0 and std.ascii.isUpper(byte)) try code.append(a, '_');
        try code.append(a, std.ascii.toLower(byte));
    }
    return code.items;
}

pub fn main(init: std.process.Init) !void {
    const gpa = init.gpa;
    const read_buf = try gpa.alloc(u8, 32 * 1024 * 1024);
    defer gpa.free(read_buf);
    var reader = std.Io.File.stdin().reader(init.io, read_buf);
    var write_buf: [4096]u8 = undefined;
    var writer = std.Io.File.stdout().writer(init.io, &write_buf);
    var peers: Peers = .empty;
    defer {
        var entries = peers.iterator();
        while (entries.next()) |entry| {
            entry.value_ptr.deinit();
            gpa.free(entry.key_ptr.*);
        }
        peers.deinit(gpa);
    }

    while (try reader.interface.takeDelimiter('\n')) |line| {
        var arena = std.heap.ArenaAllocator.init(gpa);
        defer arena.deinit();
        if (dispatch(gpa, arena.allocator(), &peers, line)) |result| {
            var reply = result;
            defer if (reply) |*value| value.deinit();
            try writer.interface.print("{{\"status\":\"ok\",\"result\":{s}}}\n", .{
                if (reply) |*value| value.bytes() else "null",
            });
        } else |err| {
            try std.json.Stringify.value(.{
                .status = try statusName(arena.allocator(), err),
                .diagnostic = @errorName(err),
            }, .{}, &writer.interface);
            try writer.interface.writeByte('\n');
        }
        try writer.interface.flush();
    }
}
