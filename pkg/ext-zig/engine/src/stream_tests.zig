// The host's side of event streams, over the SDK's example (../../examples/streams.zig), named by
// EXT_ZIG_STREAMS_GUEST. Skipped without it.
const std = @import("std");
const engine = @import("root.zig");
const testing = std.testing;
extern fn getenv([*c]const u8) ?[*:0]const u8;

const descriptor =
    \\{"apiVersion":"ext.io.pc/v1","identity":{"id":"example/streams","revision":"1"},"contracts":[{"name":"ext.stream","version":"v2","operations":[{"name":"open"},{"name":"read"},{"name":"send"},{"name":"stop"},{"name":"close"}]}],"reverse":[{"name":"ext.stream.signal","version":"v2","operations":[{"name":"ready"}]}]}
;
// A read waits for the guest's signal: the timer is too far off to stand in for one.
const options: engine.EventStreamOptions = .{ .poll_ms = 60_000 };
fn allow(_: ?*anyopaque, _: [*c]const u8, _: usize) callconv(.c) i32 {
    return 0;
}
fn started() !engine.Host {
    const guest = getenv("EXT_ZIG_STREAMS_GUEST") orelse return error.SkipZigTest;
    var host = try engine.Host.init(.{ .executable = std.mem.span(guest) }, descriptor, .{ .verify = allow, .authorize = allow });
    errdefer host.deinit();
    try host.start(.{});
    return host;
}
const Batch = struct { items: []const struct { seq: u64, value: std.json.Value }, state: []const u8, @"error": ?struct { code: []const u8, message: []const u8 } = null };
const Position = struct { id: []const u8, lifetime: ?[]const u8, after: u64, ack: u64, input: u64 };
fn parsed(comptime T: type, a: std.mem.Allocator, got: engine.Text) !T {
    var text = got;
    defer text.deinit();
    return std.json.parseFromSliceLeaky(T, a, text.bytes(), .{ .allocate = .alloc_always });
}

test "a host reads a stream to its end" {
    var host = try started();
    defer host.deinit();
    var stream = try host.openStream("{\"count\":5000}", options);
    defer stream.deinit();
    var seen: u64 = 0;
    while (true) {
        var arena = std.heap.ArenaAllocator.init(testing.allocator);
        defer arena.deinit();
        const batch = try parsed(Batch, arena.allocator(), try stream.read(.{}));
        for (batch.items) |item| {
            seen += 1;
            try testing.expectEqual(seen, item.seq);
            try testing.expectEqual(@as(i64, @intCast(seen)), item.value.integer);
        }
        try stream.ack(seen);
        if (std.mem.eql(u8, batch.state, "running")) continue;
        try testing.expectEqualStrings("done", batch.state);
        break;
    }
    try testing.expectEqual(@as(u64, 5000), seen);
    try stream.close();
}

fn echo(stream: *const engine.EventStream, failure: *?anyerror) void {
    for (0..50) |_| stream.send("{\"n\":1}") catch |e| {
        failure.* = e;
        return;
    };
}
test "a host sends while it reads, and stops" {
    var host = try started();
    defer host.deinit();
    var stream = try host.openStream("{\"echo\":true}", options);
    defer stream.deinit();
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    const none = try parsed(Batch, a, try stream.read(.{ .timeout_ms = 50 }));
    try testing.expectEqual(@as(usize, 0), none.items.len);
    var failure: ?anyerror = null;
    const sending = try std.Thread.spawn(.{}, echo, .{ &stream, &failure });
    var seen: usize = 0;
    var broken: ?anyerror = null;
    while (seen < 50) {
        const batch = parsed(Batch, a, stream.read(.{}) catch |e| {
            broken = e;
            break;
        }) catch |e| {
            broken = e;
            break;
        };
        if (batch.items.len == 0) break;
        seen += batch.items.len;
    }
    sending.join();
    if (failure) |e| return e;
    if (broken) |e| return e;
    try testing.expectEqual(@as(usize, 50), seen);
    try stream.stop();
    try testing.expectEqualStrings("stopped", (try parsed(Batch, a, try stream.read(.{}))).state);
    try testing.expectError(error.Sequence, stream.send("1"));
}

test "what a plugin says when it refuses to open" {
    var host = try started();
    defer host.deinit();
    var said: engine.Text = .{};
    var asking = options;
    asking.refusal = &said;
    try testing.expectError(error.Refused, host.openStream("{\"what\":1}", asking));
    defer said.deinit();
    try testing.expect(std.mem.startsWith(u8, said.bytes(), "{\"error\":{\"code\":\"invalid\",\"message\":\"unknown parameters\""));
    try testing.expectError(error.Refused, host.openStream("[]", options));
}

test "a stream is read on by its id" {
    var host = try started();
    defer host.deinit();
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    var first = try host.openStream("{\"count\":3,\"fail\":\"exit_1\"}", options);
    const one = parsed(Batch, a, try first.read(.{ .limit = 1 }));
    const kept = parsed(Position, a, try first.position());
    first.deinit(); // only here: the plugin keeps the stream
    try testing.expectEqual(@as(usize, 1), (try one).items.len);
    const at = try kept;
    try testing.expectEqualStrings("session", at.lifetime.?);
    const again_at: engine.EventStreamPosition = .{ .id = at.id, .after = at.after, .input = at.input };
    var again = try host.resumeStream(again_at, options);
    defer again.deinit();
    var seen: usize = 1;
    const last = while (true) {
        const batch = try parsed(Batch, a, try again.read(.{}));
        seen += batch.items.len;
        if (!std.mem.eql(u8, batch.state, "running")) break batch;
    };
    try testing.expectEqual(@as(usize, 3), seen);
    try testing.expectEqualStrings("exit_1", last.@"error".?.code);
    try again.close();
    var gone = try host.resumeStream(again_at, options);
    defer gone.deinit();
    try testing.expectError(error.NotFound, gone.read(.{}));
    try testing.expectError(error.Invalid, host.resumeStream(.{ .id = "a\"b" }, options));
}
