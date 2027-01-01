//! library.zig on lib/ledger and lib/agenda: the cases every language's binding runs
//! (lib/<library>/testdata/binding/v1/cases.json). scripts/library-cases.sh builds both and runs it.
const std = @import("std");
const Library = @import("ext_engine_library").Library;
const Object = @import("ext_engine_library").Object;
const Built = @import("ext_engine_library").Built;
const options = @import("build_options");
const Value = std.json.Value;

fn matches(want: Value, got: Value) bool {
    switch (want) {
        .object => |w| {
            if (got != .object or (w.count() == 0 and got.object.count() != 0)) return false;
            var members = w.iterator();
            while (members.next()) |m| if (!matches(m.value_ptr.*, got.object.get(m.key_ptr.*) orelse return false)) return false;
            return true;
        },
        .array => |w| {
            if (got != .array or w.items.len != got.array.items.len) return false;
            for (w.items, got.array.items) |a, b| if (!matches(a, b)) return false;
            return true;
        },
        .string => |w| return got == .string and std.mem.eql(u8, w, got.string),
        .bool => |w| return got == .bool and w == got.bool,
        .null => return got == .null,
        else => return number(want) != null and number(want) == number(got),
    }
}

fn number(value: Value) ?f64 {
    return switch (value) {
        .integer => |n| @floatFromInt(n),
        .float => |n| n,
        .number_string => |n| std.fmt.parseFloat(f64, n) catch null,
        else => null,
    };
}

/// The error a code is given as: `not_found` is `NotFound`, and `io` `IO`.
fn sameCode(err: anyerror, code: []const u8) bool {
    var buffer: [64]u8 = undefined;
    var len: usize = 0;
    for (code) |c| if (c != '_') {
        buffer[len] = c;
        len += 1;
    };
    return std.ascii.eqlIgnoreCase(@errorName(err), buffer[0..len]);
}

const Run = struct {
    a: std.mem.Allocator,
    library: *const Library,
    directory: []const u8,
    objects: std.StringHashMapUnmanaged(*Object) = .empty,

    fn step(self: *Run, value: Value) !Value {
        const s = value.object;
        var input: Value = .{ .object = .empty };
        if (s.get("input")) |given| {
            var members = given.object.iterator();
            while (members.next()) |m| try input.object.put(self.a, m.key_ptr.*, m.value_ptr.*);
        }
        if (s.get("paths")) |paths| {
            var members = paths.object.iterator();
            while (members.next()) |m|
                try input.object.put(self.a, m.key_ptr.*, .{ .string = try std.fs.path.join(self.a, &.{ self.directory, m.value_ptr.string }) });
        }
        const json = try std.json.Stringify.valueAlloc(self.a, input, .{});
        if (s.get("open")) |kind| {
            var built: std.ArrayList(Built) = .empty;
            if (s.get("objects")) |names| {
                var members = names.object.iterator();
                while (members.next()) |m| try built.append(self.a, .{ m.key_ptr.*, self.objects.get(m.value_ptr.string).? });
            }
            const object = try self.a.create(Object);
            object.* = try self.library.open(kind.string, json, built.items);
            try self.objects.put(self.a, s.get("as").?.string, object);
            return .null;
        }
        if (s.get("close")) |name| {
            try self.objects.get(name.string).?.close();
            return .null;
        }
        const operation = s.get("call").?.string;
        var result = if (s.get("on")) |on| try self.objects.get(on.string).?.call(operation, json) else try self.library.call(operation, json);
        defer result.deinit();
        return std.json.parseFromSliceLeaky(Value, self.a, result.json(), .{ .allocate = .alloc_always });
    }
};

fn runCases(name: []const u8, path: []const u8) !void {
    const gpa = std.testing.allocator;
    const io = std.testing.io;
    var arena = std.heap.ArenaAllocator.init(gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const library = try Library.load(gpa, name, path);
    const file = try std.fs.path.join(a, &.{ options.lib, name["ext_".len..], "testdata/binding/v1/cases.json" });
    const data = try std.Io.Dir.cwd().readFileAlloc(io, file, a, .limited(4 << 20));
    const cases = (try std.json.parseFromSliceLeaky(Value, a, data, .{})).object.get("cases").?.array.items;
    try std.testing.expect(cases.len != 0);
    for (cases) |case| {
        var tmp = std.testing.tmpDir(.{});
        defer tmp.cleanup();
        var run: Run = .{ .a = a, .library = &library, .directory = try tmp.dir.realPathFileAlloc(io, ".", a) };
        for (case.object.get("steps").?.array.items) |s| {
            errdefer std.debug.print("{s}: {s}: {s}\n", .{ name, case.object.get("name").?.string, std.json.Stringify.valueAlloc(a, s, .{}) catch "" });
            if (s.object.get("code")) |code| {
                if (run.step(s)) |_| return error.TestExpectedError else |err| if (!sameCode(err, code.string)) return err;
                continue;
            }
            const got = try run.step(s);
            if (s.object.get("expect")) |want| if (!matches(want, got)) {
                std.debug.print("got {s}\n", .{try std.json.Stringify.valueAlloc(a, got, .{})});
                return error.TestUnexpectedResult;
            };
        }
    }
}

test "the ledger's cases" {
    try runCases("ext_ledger", options.ledger orelse return error.SkipZigTest);
}

test "the agenda's cases" {
    try runCases("ext_agenda", options.agenda orelse return error.SkipZigTest);
}

test "what cannot be loaded" {
    const gpa = std.testing.allocator;
    try std.testing.expectError(error.FileNotFound, Library.load(gpa, "ext_ledger", "/does/not/exist/libext_ledger.so"));
    try std.testing.expectError(error.InvalidName, Library.load(gpa, "../ext_ledger", "libext_ledger.so"));
    try std.testing.expectError(error.Missing, Library.load(gpa, "ext_ledger", options.agenda orelse return error.SkipZigTest));
}
