// The shared cases every implementation of ext.stream/v2 runs (lib/pledge/testdata/v1/stream-cases.json),
// then what they leave to the binding, all over a connection served on a thread of its own.
const std = @import("std");
const w = @import("wire.zig");
const f = @import("frames.zig");
const author = @import("author.zig");
const jsonline = @import("jsonline.zig");
const es = @import("event_streams.zig");
const readFixture = @import("frames_tests.zig").readFixture;
const A = w.Allocator;
const testing = std.testing;

// Bytes one thread writes and another reads. A read of an ended pipe is the end of input.
const Pipe = struct {
    mutex: std.atomic.Mutex = .unlocked,
    data: std.ArrayList(u8) = .empty,
    at: usize = 0,
    ended: bool = false,
    fn write(ctx: *anyopaque, bytes: []const u8, _: i128) !usize {
        const self: *Pipe = @ptrCast(@alignCast(ctx));
        w.lock(&self.mutex);
        defer self.mutex.unlock();
        try self.data.appendSlice(testing.allocator, bytes);
        return bytes.len;
    }
    fn read(ctx: *anyopaque, out: []u8, _: i128) !usize {
        const self: *Pipe = @ptrCast(@alignCast(ctx));
        while (true) {
            w.lock(&self.mutex);
            const left = self.data.items[self.at..];
            const n = @min(left.len, out.len);
            @memcpy(out[0..n], left[0..n]);
            self.at += n;
            const over = self.ended;
            self.mutex.unlock();
            if (n > 0 or over) return n;
            w.sleepMillisecond();
        }
    }
};
const Duplex = struct {
    in: *Pipe,
    out: *Pipe,
    fn read(ctx: *anyopaque, out: []u8, d: i128) !usize {
        const self: *Duplex = @ptrCast(@alignCast(ctx));
        return Pipe.read(self.in, out, d);
    }
    fn write(ctx: *anyopaque, bytes: []const u8, d: i128) !usize {
        const self: *Duplex = @ptrCast(@alignCast(ctx));
        return Pipe.write(self.out, bytes, d);
    }
    fn close(_: *anyopaque) void {}
    fn connection(self: *Duplex) jsonline.Connection {
        return .{ .io = .{ .context = self, .read = read, .write = write, .close = close } };
    }
};

fn allow(_: w.Request) !void {}
var scope: []const u8 = "host";
fn scopeOf(_: *author.Context, _: w.Request) ![]const u8 {
    return scope;
}

// A host on one served connection, and the count of signals it was sent.
fn HostOf(comptime Work: type) type {
    return struct {
        const Self = @This();
        arena: std.heap.ArenaAllocator,
        to_guest: Pipe = .{},
        to_host: Pipe = .{},
        guest_end: Duplex,
        host_end: Duplex,
        conn: jsonline.Connection,
        streams: *es.EventStreams(Work),
        guest: author.Guest,
        serving: std.Thread,
        failure: ?anyerror = null,
        signals: usize = 0,

        fn init(options: es.Options) !*Self {
            const self = try testing.allocator.create(Self);
            self.* = .{ .arena = .init(testing.allocator), .guest_end = undefined, .host_end = undefined, .conn = undefined, .streams = undefined, .guest = undefined, .serving = undefined };
            self.guest_end = .{ .in = &self.to_guest, .out = &self.to_host };
            self.host_end = .{ .in = &self.to_host, .out = &self.to_guest };
            self.conn = self.host_end.connection();
            var o = options;
            o.scope = scopeOf;
            self.streams = try es.EventStreams(Work).init(testing.allocator, o);
            var registry = try author.Registry.init(testing.allocator, .{ .id = "zig/streams", .revision = "1" });
            defer registry.deinit();
            try self.streams.register(&registry);
            self.guest = try registry.guest(allow);
            self.serving = try std.Thread.spawn(.{}, serve, .{self});
            const a = self.arena.allocator();
            try self.send(try std.fmt.allocPrint(a, "{{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"hello\",\"operation\":\"session.hello\",\"deadline\":\"{s}\"}}", .{try w.timestamp(a, w.now() + w.timeout_ns)}));
            const reverse = try w.field(try w.field(try self.receive(), "payload"), "reverse");
            try testing.expectEqual(@as(usize, 1), reverse.array.items.len);
            try testing.expectEqualStrings("ext.stream.signal", try w.string(try w.field(reverse.array.items[0], "name")));
            return self;
        }
        fn serve(self: *Self) void {
            var conn = self.guest_end.connection();
            jsonline.serve(&self.guest, &conn, testing.allocator) catch |e| {
                self.failure = e;
            };
        }
        fn hangUp(self: *Self) void {
            w.lock(&self.to_guest.mutex);
            self.to_guest.ended = true;
            self.to_guest.mutex.unlock();
            self.serving.join();
        }
        fn deinit(self: *Self) !void {
            self.hangUp();
            try self.finish();
        }
        fn finish(self: *Self) !void {
            defer testing.allocator.destroy(self);
            try self.streams.deinit(10_000);
            self.guest.deinit();
            self.to_guest.data.deinit(testing.allocator);
            self.to_host.data.deinit(testing.allocator);
            self.arena.deinit();
            if (self.failure) |e| return e;
        }
        fn send(self: *Self, frame: []const u8) !void {
            try self.conn.writeFrame(frame, w.now() + w.timeout_ns);
        }
        fn receive(self: *Self) !w.Value {
            const a = self.arena.allocator();
            return w.decode(a, (try self.conn.readFrame(a, w.now() + w.timeout_ns)) orelse return error.Closed);
        }
        // The payload, or the error's code as a string in .refused.
        const Answer = union(enum) { payload: w.Value, refused: []const u8 };
        fn call(self: *Self, operation: []const u8, payload: []const u8) !Answer {
            const a = self.arena.allocator();
            try self.send(try std.fmt.allocPrint(a, "{{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"1\",\"plugin\":{{\"id\":\"zig/streams\",\"revision\":\"1\"}},\"contract\":{{\"name\":\"ext.stream\",\"version\":\"v2\"}},\"operation\":\"{s}\",\"payload\":{s},\"deadline\":\"{s}\"}}", .{ operation, payload, try w.timestamp(a, w.now() + w.timeout_ns) }));
            while (true) {
                const frame = try self.receive();
                if (frame.object.contains("frame")) {
                    try f.judgeReverseRequest(frame);
                    try testing.expect(!frame.object.contains("parent"));
                    try testing.expectEqualStrings("ready", try w.string(try w.field(frame, "operation")));
                    self.signals += 1;
                    try self.send(try std.fmt.allocPrint(a, "{{\"frame\":\"reverse_response\",\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"{s}\",\"payload\":{{}}}}", .{try w.string(try w.field(frame, "id"))}));
                } else if (frame.object.get("error")) |e| {
                    return .{ .refused = try w.string(try w.field(e, "code")) };
                } else return .{ .payload = try w.field(frame, "payload") };
            }
        }
        fn open(self: *Self, parameters: []const u8) ![]const u8 {
            const answer = try self.call("open", try std.fmt.allocPrint(self.arena.allocator(), "{{\"parameters\":{s}}}", .{parameters}));
            if (answer == .refused) return error.Refused;
            return w.string(try w.field(answer.payload, "id"));
        }
        fn read(self: *Self, id: []const u8, after: u64) !Answer {
            return self.call("read", try std.fmt.allocPrint(self.arena.allocator(), "{{\"id\":\"{s}\",\"after\":{d},\"ack\":{d},\"limit\":256,\"wait_ms\":1000}}", .{ id, after, after }));
        }
        // Reads until something is new or the stream has ended.
        fn next(self: *Self, id: []const u8, after: u64) !w.Value {
            while (true) {
                const answer = try self.read(id, after);
                if (answer == .refused) return error.Refused;
                const batch = answer.payload;
                if ((try w.field(batch, "items")).array.items.len != 0 or !w.eq(u8, try w.string(try w.field(batch, "state")), "running")) return batch;
            }
        }
        fn on(self: *Self, id: []const u8, operation: []const u8, more: []const u8) !Answer {
            return self.call(operation, try std.fmt.allocPrint(self.arena.allocator(), "{{\"id\":\"{s}\"{s}}}", .{ id, more }));
        }
        // The signals since the last look: a call's answer comes after every frame written before it.
        fn ready(self: *Self) !usize {
            _ = try self.on("no-such-stream", "close", "");
            defer self.signals = 0;
            return self.signals;
        }
    };
}

fn same(a: A, expected: w.Value, got: w.Value) !void {
    if (!equal(expected, got)) {
        std.debug.print("expected {s}\ngot {s}\n", .{ try w.encode(a, expected), try w.encode(a, got) });
        return error.Different;
    }
}
fn equal(x: w.Value, y: w.Value) bool {
    if (std.meta.activeTag(x) != std.meta.activeTag(y)) return false;
    switch (x) {
        .object => |o| {
            if (o.count() != y.object.count()) return false;
            var it = o.iterator();
            while (it.next()) |e| if (!equal(e.value_ptr.*, y.object.get(e.key_ptr.*) orelse return false)) return false;
            return true;
        },
        .array => |l| {
            if (l.items.len != y.array.items.len) return false;
            for (l.items, y.array.items) |i, j| if (!equal(i, j)) return false;
            return true;
        },
        .string => |s| return w.eq(u8, s, y.string),
        .number_string => |s| return w.eq(u8, s, y.number_string),
        .bool => |b| return b == y.bool,
        .null => return true,
        else => return false,
    }
}
fn is(host: anytype, expected: []const u8, got: w.Value) !void {
    const a = host.arena.allocator();
    try same(a, try w.decode(a, expected), got);
}

// Work the shared cases drive: it hands its stream over and ends when told to.
const Driven = struct {
    const Slot = struct { stream: *es.Stream = undefined, opened: std.atomic.Value(bool) = .init(false), end: std.atomic.Value(bool) = .init(false), failure: ?w.RemoteError = null };
    var slots: [16]Slot = undefined;
    var used: usize = 0;
    slot: *Slot,
    pub fn open(_: *author.Context, _: A, _: w.Value) !Driven {
        const slot = &slots[used];
        used += 1;
        slot.* = .{};
        return .{ .slot = slot };
    }
    pub fn run(self: *Driven, stream: *es.Stream) !void {
        self.slot.stream = stream;
        self.slot.opened.store(true, .release);
        while (!self.slot.end.load(.acquire)) w.sleepMillisecond();
        if (self.slot.failure) |e| return stream.fail(e);
    }
};
fn boundOf(case: w.Value, name: []const u8, absent: u32) !u32 {
    const options = case.object.get("options") orelse return absent;
    const v = options.object.get(name) orelse return absent;
    return std.fmt.parseInt(u32, v.number_string, 10);
}
fn textOf(v: w.Value, name: []const u8) ?[]const u8 {
    const m = v.object.get(name) orelse return null;
    return if (m == .string) m.string else null;
}
fn flag(v: w.Value, name: []const u8) bool {
    const m = v.object.get(name) orelse return false;
    return m == .bool and m.bool;
}
fn runCase(a: A, case: w.Value, at: *usize) !void {
    Driven.used = 0;
    const lifetime = if (case.object.get("options")) |o| textOf(o, "lifetime") orelse "session" else "session";
    var options: es.Options = .{ .capacity = try boundOf(case, "capacity", 8), .max_items = try boundOf(case, "max_items", 1024), .max_inputs = try boundOf(case, "max_inputs", 64), .max_bytes = try boundOf(case, "max_bytes", 4 << 20) };
    options.lifetime = std.meta.stringToEnum(@TypeOf(options.lifetime), lifetime).?;
    const host = try HostOf(Driven).init(options);
    errdefer for (Driven.slots[0..Driven.used]) |*s| s.end.store(true, .release);
    var ids: std.StringHashMapUnmanaged(w.Value) = .empty;
    var slots: std.StringHashMapUnmanaged(*Driven.Slot) = .empty;
    for ((try w.field(case, "steps")).array.items, 0..) |step, i| {
        at.* = i;
        const slot = slots.get(textOf(step, "stream") orelse "");
        if (textOf(step, "call")) |operation| {
            var payload = try w.field(step, "payload");
            if (payload == .object) if (payload.object.getPtr("id")) |id| if (id.* == .string) if (ids.get(id.string)) |real| {
                id.* = real;
            };
            scope = textOf(step, "scope") orelse "host";
            const answer = try host.call(operation, try w.encode(a, payload));
            scope = "host";
            if (answer == .refused) {
                try testing.expectEqualStrings(textOf(step, "error") orelse "no error", answer.refused);
                continue;
            }
            var got = answer.payload;
            if (w.eq(u8, operation, "open")) {
                const name = textOf(step, "as");
                try ids.put(a, try std.fmt.allocPrint(a, "${s}", .{name orelse "id"}), try w.field(got, "id"));
                _ = got.object.orderedRemove("id");
                const opened = &Driven.slots[Driven.used - 1];
                while (!opened.opened.load(.acquire)) w.sleepMillisecond();
                try slots.put(a, name orelse "", opened);
            }
            try same(a, step.object.get("response") orelse return error.Accepted, got);
        } else if (step.object.get("write")) |value| {
            const wrote = slot.?.stream.writeTimeout(value, 0);
            if (flag(step, "full")) try testing.expectError(error.Full, wrote) else if (flag(step, "closed")) try testing.expectError(error.Closed, wrote) else try wrote;
        } else if (step.object.get("finish")) |failure| {
            if (failure == .object) slot.?.failure = try w.typed(w.RemoteError, a, failure);
            const before = es.finished.load(.acquire);
            slot.?.end.store(true, .release);
            while (es.finished.load(.acquire) == before) w.sleepMillisecond();
        } else if (step.object.get("input")) |value| {
            try same(a, value, try slot.?.stream.inputTimeout(a, 0));
        } else if (step.object.contains("input_empty")) {
            try testing.expectError(error.Empty, slot.?.stream.inputTimeout(a, 0));
        } else if (step.object.get("stopping")) |stopping| {
            try testing.expectEqual(stopping.bool, slot.?.stream.stopping());
        } else if (step.object.get("ready")) |ready| {
            try testing.expectEqual(try std.fmt.parseInt(usize, ready.number_string, 10), try host.ready());
        } else return error.UnknownStep;
    }
    for (Driven.slots[0..Driven.used]) |*s| s.end.store(true, .release);
    try host.deinit();
}
test "event streams answer the shared cases" {
    if (comptime !es.supported) return error.SkipZigTest;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    const cases = (try w.field(try w.decode(a, try readFixture(a, "stream-cases.json")), "cases")).array.items;
    try testing.expect(cases.len >= 28);
    for (cases) |case| {
        var at: usize = 0;
        runCase(a, case, &at) catch |e| {
            std.debug.print("{s}, step {d}\n", .{ textOf(case, "name") orelse "?", at });
            return e;
        };
    }
}

var written: std.atomic.Value(u64) = .init(0);
const Counter = struct {
    count: u64,
    pub fn open(ctx: *author.Context, _: A, parameters: w.Value) !Counter {
        if (parameters != .number_string) return ctx.fail(.{ .code = "no_count", .message = "a count is needed" });
        return .{ .count = try std.fmt.parseInt(u64, parameters.number_string, 10) };
    }
    pub fn run(self: *Counter, stream: *es.Stream) !void {
        for (1..self.count + 1) |n| {
            try stream.write(n);
            written.store(n, .release);
        }
    }
};
test "a writer waits for the host" {
    if (comptime !es.supported) return error.SkipZigTest;
    written.store(0, .release);
    const host = try HostOf(Counter).init(.{ .max_items = 10 });
    const refused = try host.call("open", "{\"parameters\":null}");
    try testing.expectEqualStrings("no_count", refused.refused);
    const id = try host.open("2000");
    var seen: u64 = 0;
    while (true) {
        const batch = try host.next(id, seen);
        for ((try w.field(batch, "items")).array.items) |item| {
            seen += 1;
            try testing.expectEqual(seen, try std.fmt.parseInt(u64, (try w.field(item, "value")).number_string, 10));
        }
        try testing.expect(written.load(.acquire) <= seen + 10);
        if (!w.eq(u8, textOf(batch, "state").?, "running")) {
            try testing.expectEqualStrings("done", textOf(batch, "state").?);
            break;
        }
    }
    try testing.expectEqual(@as(u64, 2000), seen);
    try host.deinit();
}

var stops: std.atomic.Value(usize) = .init(0);
var releases: std.atomic.Value(usize) = .init(0);
const Echo = struct {
    prefix: []const u8,
    pub fn open(_: *author.Context, a: A, _: w.Value) !Echo {
        return .{ .prefix = try a.dupe(u8, "bye") }; // lives as long as the work
    }
    pub fn run(self: *Echo, stream: *es.Stream) !void {
        var arena = std.heap.ArenaAllocator.init(testing.allocator);
        defer arena.deinit();
        while (stream.input(arena.allocator())) |value| {
            if (value == .string and w.eq(u8, value.string, "deep")) {
                try testing.expectError(error.Invalid, stream.write(try nested(arena.allocator(), 61)));
                try stream.write(try nested(arena.allocator(), 60));
            } else try stream.write(value);
        } else |e| {
            if (e == error.Stopped) try stream.write(self.prefix);
            return e;
        }
    }
    pub fn stop(_: *Echo) void {
        _ = stops.fetchAdd(1, .acq_rel);
    }
    pub fn deinit(_: *Echo) void {
        _ = releases.fetchAdd(1, .acq_rel);
    }
    fn nested(a: A, levels: usize) !w.Value {
        const text = try a.alloc(u8, 2 * levels + 1);
        @memset(text[0..levels], '[');
        text[levels] = '1';
        @memset(text[levels + 1 ..], ']');
        return w.decode(a, text);
    }
};
test "input, a stop and a close reach the work" {
    if (comptime !es.supported) return error.SkipZigTest;
    stops.store(0, .release);
    releases.store(0, .release);
    const host = try HostOf(Echo).init(.{});
    const id = try host.open("null");
    _ = (try host.on(id, "send", ",\"input\":1,\"value\":\"x\"")).payload;
    try is(host, "{\"items\":[{\"seq\":1,\"value\":\"x\"}],\"state\":\"running\"}", try host.next(id, 0));
    _ = (try host.on(id, "send", ",\"input\":2,\"value\":\"deep\"")).payload;
    try testing.expectEqual(@as(usize, 1), (try w.field(try host.next(id, 1), "items")).array.items.len);
    _ = (try host.on(id, "stop", "")).payload;
    try is(host, "[{\"seq\":3,\"value\":\"bye\"}]", try w.field(try host.next(id, 2), "items"));
    try is(host, "{\"items\":[],\"state\":\"stopped\"}", try host.next(id, 3));
    try testing.expectEqual(@as(usize, 1), stops.load(.acquire));

    // A close ends work that waits for input.
    const other = try host.open("null");
    _ = (try host.on(other, "close", "")).payload;
    try testing.expectEqualStrings("not_found", (try host.read(other, 0)).refused);
    try host.deinit();
    try testing.expectEqual(@as(usize, 2), releases.load(.acquire));
}

const Failing = struct {
    how: []const u8,
    pub fn open(_: *author.Context, a: A, parameters: w.Value) !Failing {
        return .{ .how = try a.dupe(u8, parameters.string) };
    }
    pub fn run(self: *Failing, stream: *es.Stream) !void {
        if (w.eq(u8, self.how, "private")) return error.SecretPath;
        if (w.eq(u8, self.how, "bad")) return stream.fail(.{ .code = "bad code\n", .message = "x" });
        if (w.eq(u8, self.how, "long")) return stream.fail(.{ .code = &@as([200]u8, @splat('c')), .message = "x" });
        return stream.fail(.{ .code = "exit_1", .message = "it ended" });
    }
};
test "a failure is what the work says, or says nothing" {
    if (comptime !es.supported) return error.SkipZigTest;
    const host = try HostOf(Failing).init(.{});
    try is(host, "{\"items\":[],\"state\":\"failed\",\"error\":{\"code\":\"exit_1\",\"message\":\"it ended\"}}", try host.next(try host.open("\"said\""), 0));
    for ([_][]const u8{ "\"private\"", "\"bad\"", "\"long\"" }) |how| {
        try is(host, "{\"items\":[],\"state\":\"failed\",\"error\":{\"code\":\"failed\",\"message\":\"the stream's work failed\"}}", try host.next(try host.open(how), 0));
    }
    try host.deinit();
}

test "streams go on when the connection has ended" {
    if (comptime !es.supported) return error.SkipZigTest;
    const host = try HostOf(Driven).init(.{});
    Driven.used = 0;
    _ = try host.open("null");
    const slot = &Driven.slots[0];
    while (!slot.opened.load(.acquire)) w.sleepMillisecond();
    host.hangUp();
    try slot.stream.write(1); // its signal has nowhere to go
    try testing.expectError(error.Draining, host.streams.deinit(5));
    try testing.expect(slot.stream.stopping());
    try testing.expectError(error.Closed, slot.stream.write(2));
    slot.end.store(true, .release);
    try host.finish();
}

test "bounds out of range are refused" {
    if (comptime !es.supported) return error.SkipZigTest;
    const S = es.EventStreams(Counter);
    try testing.expectError(error.Invalid, S.init(testing.allocator, .{ .capacity = 0 }));
    try testing.expectError(error.Invalid, S.init(testing.allocator, .{ .capacity = 1025 }));
    try testing.expectError(error.Invalid, S.init(testing.allocator, .{ .max_items = 0 }));
    try testing.expectError(error.Invalid, S.init(testing.allocator, .{ .max_bytes = 1 << 19 }));
}
