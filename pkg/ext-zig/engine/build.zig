const std = @import("std");
pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});
    const include = b.option([]const u8, "engine-include", "Installed C engine headers") orelse "../../../lib/pledge/include";
    const engine_lib = b.option([]const u8, "engine-lib", "C engine library directory");
    const shared = b.option(bool, "shared", "Link the optional shared engine") orelse false;
    // ext_engine_library loads the engine's other libraries when it runs, so it needs none to build.
    const library = b.addModule("ext_engine_library", .{ .root_source_file = b.path("src/library.zig"), .target = target, .optimize = optimize, .link_libc = true });
    const library_options = b.addOptions();
    library_options.addOption([]const u8, "lib", b.root.joinString(b.allocator, "../../../lib") catch @panic("OOM"));
    library_options.addOption(?[]const u8, "ledger", b.option([]const u8, "ledger-library", "Shared library of lib/ledger, for test-library"));
    library_options.addOption(?[]const u8, "agenda", b.option([]const u8, "agenda-library", "Shared library of lib/agenda, for test-library"));
    const library_tests = b.createModule(.{ .root_source_file = b.path("src/library_tests.zig"), .target = target, .optimize = optimize, .link_libc = true });
    library_tests.addImport("ext_engine_library", library);
    library_tests.addOptions("build_options", library_options);
    b.step("test-library", "Check the binding of the engine's other libraries").dependOn(&b.addRunArtifact(b.addTest(.{ .root_module = library_tests })).step);
    const step = b.step("test", "Check the C engine binding");
    const lib = engine_lib orelse {
        step.dependOn(&b.addFail("provide -Dengine-lib=/absolute/path").step);
        return;
    };
    const translated = b.addTranslateC(.{ .root_source_file = b.path("src/bindings.h"), .target = target, .optimize = optimize });
    translated.addIncludePath(.{ .cwd_relative = include });
    const module = b.addModule("ext_pledge_engine", .{ .root_source_file = b.path("src/root.zig"), .target = target, .optimize = optimize, .link_libc = true });
    module.addImport("ffi", translated.createModule());
    module.addLibraryPath(.{ .cwd_relative = lib });
    module.addRPath(.{ .cwd_relative = lib });
    module.linkSystemLibrary(if (shared) "ext_pledge_host" else "ext_pledge_host_static", .{});
    module.linkSystemLibrary("pthread", .{});
    module.linkSystemLibrary("m", .{});
    // The shared-library backend loads guests with dlopen, which older glibc keeps in libdl.
    if (!shared and target.result.os.tag == .linux) module.linkSystemLibrary("dl", .{});
    const tests = b.addTest(.{ .root_module = module });
    const run = b.addRunArtifact(tests);
    step.dependOn(&run.step);
    const peer_driver = b.createModule(.{
        .root_source_file = b.path("testdata/peer-driver.zig"),
        .target = target,
        .optimize = optimize,
    });
    peer_driver.addImport("ext_pledge_engine", module);
    const peer_driver_exe = b.addExecutable(.{ .name = "ext-zig-peer-driver", .root_module = peer_driver });
    b.step("peer-driver", "Build the shared peer conformance adapter").dependOn(&b.addInstallArtifact(peer_driver_exe, .{}).step);
    // The archive and download fixtures every binding runs. They are outside this
    // package, so the tests skip when the directory is not there.
    const fixtures = b.option([]const u8, "fixtures", "Directory of lib/pledge/testdata/v1") orelse (b.root.joinString(b.allocator, "../../../lib/pledge/testdata/v1") catch @panic("OOM"));
    const options = b.addOptions();
    options.addOption([]const u8, "fixtures", fixtures);
    options.addOption([]const u8, "origin", b.root.joinString(b.allocator, "testdata/origin.py") catch @panic("OOM"));
    for ([_][]const u8{ "src/archive_tests.zig", "src/download_tests.zig" }) |path| {
        const fixture_module = b.createModule(.{ .root_source_file = b.path(path), .target = target, .optimize = optimize, .link_libc = true });
        fixture_module.addImport("ext_pledge_engine", module);
        fixture_module.addOptions("build_options", options);
        step.dependOn(&b.addRunArtifact(b.addTest(.{ .root_module = fixture_module })).step);
    }
}
