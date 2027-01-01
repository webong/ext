const std = @import("std");

/// The portable core of the C engine, as `core_sources` names it in lib/pledge/CMakeLists.txt:
/// what a guest needs, with no host, filesystem or process code. Zig compiles it for any target,
/// WASI included, so the SDK needs neither CMake nor a prebuilt library.
const core_sources = [_][]const u8{
    "src/common.c",   "src/wire.c",  "src/progress.c",      "src/reverse.c",  "src/endpoint.c",
    "src/services.c", "src/guest.c", "src/pledge_sha256.c", "src/packages.c",
    "src/sandbox_rules.c",
};
/// The addon's event streams (lib/pledge/src/event_streams.c), for a target with threads.
const stream_sources = [_][]const u8{"src/event_streams.c"};
const util_sources = [_][]const u8{ "sha256/sha256.c", "yyjson/yyjson.c" };

/// The flags the engine is compiled with. Every function the vendored parser declares is renamed
/// `ext_host_private_<name>`, declarations and definitions alike, so linking the engine into an
/// application that has a parser of its own cannot collide: `lib/pledge/CMakeLists.txt` does the
/// same with a generated header, and the vendored source stays unmodified.
fn parserFlags(b: *std.Build, util_dir: []const u8) []const []const u8 {
    const sub = b.pathJoin(&.{ util_dir, "yyjson/yyjson.h" });
    // A relative directory is the build root's, wherever `zig build` was started from.
    const path = if (std.fs.path.isAbsolute(sub)) sub else b.root.joinString(b.allocator, sub) catch @panic("OOM");
    const source = std.Io.Dir.cwd().readFileAlloc(b.graph.io, path, b.allocator, .limited(16 << 20)) catch |err|
        std.debug.panic("cannot read {s}: {s}", .{ path, @errorName(err) });
    var flags: std.ArrayList([]const u8) = .empty;
    flags.appendSlice(b.allocator, &.{ "-std=c11", "-Wall", "-Wextra", "-DEXT_PLEDGE_HOST_STATIC", "-Dyyjson_api=" }) catch @panic("OOM");
    var lines = std.mem.splitScalar(u8, source, '\n');
    while (lines.next()) |line| {
        if (!std.mem.startsWith(u8, line, "yyjson_api ")) continue;
        // The first identifier followed by an opening parenthesis names the function.
        const open = std.mem.indexOfScalar(u8, line, '(') orelse @panic("unrecognized parser declaration");
        var start = open;
        while (start > 0 and (std.ascii.isAlphanumeric(line[start - 1]) or line[start - 1] == '_')) start -= 1;
        if (start == open) @panic("unrecognized parser declaration");
        const name = line[start..open];
        flags.append(b.allocator, b.fmt("-D{s}=ext_host_private_{s}", .{ name, name })) catch @panic("OOM");
    }
    return flags.items;
}

/// A path below the engine directory: the build root's when the directory is relative.
fn enginePath(b: *std.Build, engine_dir: []const u8, sub: []const u8) std.Build.LazyPath {
    const path = if (sub.len == 0) engine_dir else b.pathJoin(&.{ engine_dir, sub });
    return if (std.fs.path.isAbsolute(path)) .{ .cwd_relative = path } else b.path(path);
}

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});
    // The package carries the C engine and its utilities in the checkout's layout.
    const engine_dir = b.option([]const u8, "engine-src", "Directory of the C engine sources (default csrc/lib/pledge)") orelse "csrc/lib/pledge";
    const util_dir = b.pathJoin(&.{ engine_dir, "..", "..", "util" });

    const include = enginePath(b, engine_dir, "include");
    // The engine is built the way CMake builds it for release: optimized, without the undefined-behavior
    // traps a safe Zig build adds to C (its own CI runs it under the sanitizers). A WebAssembly module is
    // built for size, because the host that runs it compiles it on load. A Debug build stays Debug.
    const engine_optimize: std.builtin.Optimize = if (optimize == .debug) .debug else if (target.result.cpu.arch.isWasm()) .small else .fast;
    // Position independent, since a guest can be built as a shared library.
    const engine = b.createModule(.{ .target = target, .optimize = engine_optimize, .link_libc = true, .pic = true });
    const flags = parserFlags(b, util_dir);
    engine.addCSourceFiles(.{
        .root = enginePath(b, engine_dir, ""),
        .files = &core_sources,
        .flags = flags,
    });
    if (target.result.os.tag != .wasi) {
        const windows = target.result.os.tag == .windows;
        engine.addCSourceFiles(.{ .root = enginePath(b, engine_dir, ""), .files = &stream_sources, .flags = flags });
        engine.addCSourceFile(.{ .file = enginePath(b, engine_dir, if (windows) "src/random_win32.c" else "src/random_posix.c"), .flags = flags });
        if (windows) engine.linkSystemLibrary("bcrypt", .{});
    }
    engine.addCSourceFiles(.{
        .root = enginePath(b, util_dir, ""),
        .files = &util_sources,
        .flags = flags,
    });
    engine.addIncludePath(include);
    engine.addIncludePath(enginePath(b, engine_dir, "src"));
    engine.addIncludePath(enginePath(b, util_dir, "sha256"));
    engine.addIncludePath(enginePath(b, util_dir, "yyjson"));
    const engine_lib = b.addLibrary(.{ .name = "ext_pledge_guest", .linkage = .static, .root_module = engine });

    b.step("engine", "Compile the C engine core for the target").dependOn(&engine_lib.step);

    const ffi = b.addTranslateC(.{ .root_source_file = b.path("src/ffi.h"), .target = target, .optimize = optimize });
    ffi.addIncludePath(include);

    const sdk = b.addModule("ext_io", .{ .root_source_file = b.path("src/root.zig"), .target = target, .optimize = optimize, .link_libc = true });
    sdk.addImport("ffi", ffi.createModule());
    sdk.linkLibrary(engine_lib);
    const tests = b.addTest(.{ .root_module = sdk });
    const run = b.addRunArtifact(tests);
    b.step("test", "Run SDK conformance tests").dependOn(&run.step);
    for ([_][]const u8{ "guest", "frames", "capability", "capability-host", "host", "shared", "streams" }) |name| {
        if (target.result.os.tag == .wasi and (std.mem.eql(u8, name, "host") or std.mem.eql(u8, name, "shared") or std.mem.eql(u8, name, "streams") or std.mem.eql(u8, name, "capability-host"))) continue;
        const module = b.createModule(.{ .root_source_file = b.path(b.fmt("examples/{s}.zig", .{name})), .target = target, .optimize = optimize, .link_libc = true });
        module.addImport("ext_io", sdk);
        if (std.mem.eql(u8, name, "shared")) {
            b.installArtifact(b.addLibrary(.{ .name = "ext-zig-guest", .root_module = module, .linkage = .dynamic }));
        } else {
            b.installArtifact(b.addExecutable(.{ .name = b.fmt("ext-zig-{s}", .{name}), .root_module = module }));
        }
    }
}
