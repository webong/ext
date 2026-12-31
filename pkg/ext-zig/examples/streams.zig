// An addon with event streams, which a host reads through the engine (engine/src/stream_tests.zig).
// Its parameters say what the work does: {"count":n} writes 1 to n, {"echo":true} answers each input,
// and {"fail":"code"} ends with that error.
const std = @import("std");
const sdk = @import("ext_io");
const w = sdk.wire;
const Work = struct {
    count: u64,
    echo: bool,
    failure: []const u8,
    pub fn open(ctx: *sdk.author.Context, a: w.Allocator, parameters: w.Value) !Work {
        const P = struct { count: u64 = 0, echo: bool = false, fail: []const u8 = "" };
        const p = w.typed(P, a, parameters) catch return ctx.fail(.{ .code = "invalid", .message = "unknown parameters" });
        return .{ .count = p.count, .echo = p.echo, .failure = p.fail };
    }
    pub fn run(self: *Work, stream: *sdk.event_streams.Stream) !void {
        for (1..self.count + 1) |n| try stream.write(n);
        while (self.echo) {
            var arena = std.heap.ArenaAllocator.init(std.heap.page_allocator);
            defer arena.deinit();
            try stream.write(stream.input(arena.allocator()) catch break);
        }
        if (self.failure.len != 0) return stream.fail(.{ .code = self.failure, .message = "the work was told to fail" });
    }
};
fn allow(_: w.Request) !void {}
pub fn main() !void {
    const a = std.heap.page_allocator;
    const streams = try sdk.event_streams.EventStreams(Work).init(a, .{});
    defer streams.deinit(5000) catch {};
    var registry = try sdk.author.Registry.init(a, .{ .id = "example/streams", .revision = "1" });
    defer registry.deinit();
    try streams.register(&registry);
    var guest = try registry.guest(allow);
    defer guest.deinit();
    var stdio: sdk.jsonline.Stdio = .{};
    var conn = stdio.connection();
    try sdk.jsonline.serve(&guest, &conn, a);
}
