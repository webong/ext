//! One of the engine's C libraries (`ext_ledger`, `ext_agenda` and any that follows) through the one
//! interface they all have: a library opens objects, runs operations with JSON in and out, and
//! describes itself. What a library can do, and what each operation takes and returns, is its
//! description (`describe`, the library's interface.json); nothing here knows one library from
//! another, and nothing here links one: it is loaded when it is opened, on Linux and macOS.
//!
//!     var ledger = try Library.load(gpa, "ext_ledger", "libext_ledger.so");
//!     var store = try ledger.open("store", "{\"backend\":\"memory\"}", &.{});
//!     defer store.close() catch {};
//!     var changes = try store.call("changes", "{\"limit\":10}");
//!     defer changes.deinit();
//!     // changes.json() is the answer
//!
//! A `Library` and an `Object` may be used from several threads; do not copy an `Object`, and close it
//! after its calls have returned. To run addons use the engine binding in root.zig, which serves their
//! callbacks as well.
const std = @import("std");

/// The libraries' codes, by name. `Closed` is an object that `close` has ended, and `UnknownStatus` a
/// code with no name here.
pub const Status = error{ Invalid, NotFound, Changed, Exists, Denied, TooLarge, Expired, Unsupported, Unavailable, Busy, Canceled, Timeout, IO, Closed, UnknownStatus };

const statuses = std.StaticStringMap(Status).initComptime(.{
    .{ "invalid", error.Invalid },         .{ "not_found", error.NotFound }, .{ "changed", error.Changed },
    .{ "exists", error.Exists },           .{ "denied", error.Denied },      .{ "too_large", error.TooLarge },
    .{ "expired", error.Expired },         .{ "busy", error.Busy },          .{ "unsupported", error.Unsupported },
    .{ "unavailable", error.Unavailable }, .{ "io", error.IO },              .{ "canceled", error.Canceled },
    .{ "timeout", error.Timeout },         .{ "closed", error.Closed },
});

const Exports = struct {
    abi_version: *const fn () callconv(.c) u32,
    open: *const fn ([*]const u8, usize, *u64) callconv(.c) c_int,
    call: *const fn (u64, [*:0]const u8, [*]const u8, usize, *?[*]u8, *usize) callconv(.c) c_int,
    close: *const fn (u64) callconv(.c) c_int,
    free: *const fn (?*anyopaque) callconv(.c) void,
    code_name: *const fn (c_int) callconv(.c) ?[*:0]const u8,
};

/// An operation's answer, freed with `deinit`.
pub const Result = struct {
    data: ?[*]u8,
    len: usize,
    free: *const fn (?*anyopaque) callconv(.c) void,

    pub fn json(self: *const Result) []const u8 {
        return if (self.data) |data| data[0..self.len] else "null";
    }
    pub fn deinit(self: *Result) void {
        self.free(self.data);
        self.data = null;
    }
};

/// An open object the config of another names: the member, and the object.
pub const Built = struct { []const u8, *const Object };

pub const Library = struct {
    gpa: std.mem.Allocator,
    exports: Exports,

    /// Loads the library with the prefix `name` from the shared library at `path` (a file name alone is
    /// looked for where the system's loader does), which is never unloaded. `error.Missing` is a file
    /// that is another library, and `error.Unsupported` another version of the interface. `gpa` is used
    /// while a call runs, and must allow several threads if they do.
    pub fn load(gpa: std.mem.Allocator, name: []const u8, path: []const u8) !Library {
        if (!isPrefix(name)) return error.InvalidName;
        var library = try std.DynLib.open(path);
        errdefer library.close();
        var self: Library = .{ .gpa = gpa, .exports = undefined };
        var symbol: [96]u8 = undefined;
        inline for (@typeInfo(Exports).@"struct".field_names) |field| {
            const full = std.mem.printSentinel(&symbol, "{s}_{s}", .{ name, field }, 0) catch return error.InvalidName;
            @field(self.exports, field) = library.lookup(@FieldType(Exports, field), full) orelse return error.Missing;
        }
        var description = try self.describe();
        defer description.deinit();
        const About = struct { library: []const u8, abi_version: u32 };
        const about = std.json.parseFromSlice(About, gpa, description.json(), .{ .ignore_unknown_fields = true }) catch |err| switch (err) {
            error.OutOfMemory => return error.OutOfMemory,
            else => return error.Unsupported,
        };
        defer about.deinit();
        if (!std.mem.eql(u8, about.value.library, name) or about.value.abi_version != self.exports.abi_version()) return error.Unsupported;
        return self;
    }

    /// The library's own description: its objects, their operations, and what each takes.
    pub fn describe(self: *const Library) !Result {
        return self.run(0, "describe", "{}");
    }

    /// Runs one of the library's own operations. `input` is a JSON object.
    pub fn call(self: *const Library, operation: []const u8, input: []const u8) !Result {
        return self.run(0, operation, input);
    }

    /// Opens an object of `kind`. `config` is a JSON object, and each of `objects` an open object the
    /// new one is built on, which cannot be closed before it. The `Library` must outlive the `Object`.
    pub fn open(self: *const Library, kind: []const u8, config: []const u8, objects: []const Built) !Object {
        var arena = std.heap.ArenaAllocator.init(self.gpa);
        defer arena.deinit();
        const a = arena.allocator();
        var value = std.json.parseFromSliceLeaky(std.json.Value, a, config, .{}) catch |err| switch (err) {
            error.OutOfMemory => return error.OutOfMemory,
            else => return error.Invalid,
        };
        if (value != .object) return error.Invalid;
        try value.object.put(a, "object", .{ .string = kind });
        for (objects) |built| {
            const member, const object = built;
            if (object.handle == 0) return error.Closed;
            try value.object.put(a, member, .{ .integer = std.math.cast(i64, object.handle) orelse return error.Invalid });
        }
        const bytes = try std.json.Stringify.valueAlloc(a, value, .{});
        var handle: u64 = 0;
        try self.check(self.exports.open(bytes.ptr, bytes.len, &handle));
        return .{ .library = self, .handle = handle };
    }

    fn run(self: *const Library, handle: u64, operation: []const u8, input: []const u8) !Result {
        const name = try self.gpa.dupeSentinel(u8, operation, 0);
        defer self.gpa.free(name);
        var result: Result = .{ .data = null, .len = 0, .free = self.exports.free };
        errdefer result.deinit();
        try self.check(self.exports.call(handle, name.ptr, input.ptr, input.len, &result.data, &result.len));
        return result;
    }

    fn check(self: *const Library, code: c_int) Status!void {
        if (code == 0) return;
        const name = self.exports.code_name(code) orelse return error.UnknownStatus;
        return statuses.get(std.mem.span(name)) orelse error.UnknownStatus;
    }
};

/// An object a library opened (`Library.open`), which stays open until `close`.
pub const Object = struct {
    library: *const Library,
    handle: u64,

    /// Runs one operation. It blocks until the library answers; where the operation takes
    /// `timeout_ms`, that bounds the wait.
    pub fn call(self: *const Object, operation: []const u8, input: []const u8) !Result {
        if (self.handle == 0) return error.Closed;
        return self.library.run(self.handle, operation, input);
    }

    /// Closes the object; closing it again does nothing. `error.Busy` while another open object is
    /// built on it, and then it stays open.
    pub fn close(self: *Object) Status!void {
        if (self.handle == 0) return;
        try self.library.check(self.library.exports.close(self.handle));
        self.handle = 0;
    }
};

fn isPrefix(name: []const u8) bool {
    if (name.len == 0 or !std.ascii.isLower(name[0])) return false;
    for (name) |c| if (!std.ascii.isLower(c) and !std.ascii.isDigit(c) and c != '_') return false;
    return true;
}
