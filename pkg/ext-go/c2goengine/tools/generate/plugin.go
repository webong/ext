// Plugin-specific translation recipe.
package generate

import (
	"bytes"
	"context"
	"fmt"
	"io"
	"os"
	"path"
	"path/filepath"
	"regexp"
	"runtime"
	"slices"
	"strings"
)

// The translation is made from a copy of the sources with these changes, which keep the repository's
// own files as they are. Each is checked, so a source that moves out from under one is an error and
// not a silently different translation.
var edits = []struct{ file, old, new string }{
	// yyjson leaves compiler barriers as inline assembly for GCC; ccgo translates no assembly.
	{"util/yyjson/yyjson.h", "#   define YYJSON_IS_REAL_GCC 1", "#   define YYJSON_IS_REAL_GCC 0"},
	// ... and 128-bit integers, which ccgo does not support everywhere (not on windows/arm64). -U on
	// the compiler's own macro is not honored on every platform, so the switch is set in the source.
	{"util/yyjson/yyjson.c", "#    define YYJSON_HAS_INT128 1", "#    define YYJSON_HAS_INT128 0"},
	// miniz's inflate decoder is a coroutine (cases inside loops) that ccgo translates to gotos into
	// blocks, which Go refuses: the store's archive code gets a decoder that refuses (shim/tinfl_none.c).
	{"lib/pledge/src/archive.c", `#include "miniz/miniz_tinfl.c"`, `#include "tinfl_none.c"`},
}

// defines and flags passed to ccgo, besides the include directories and the sources. They give the
// translator plain C where yyjson would use compiler extensions: no alignment or inlining attributes
// and no 128-bit integers (the last is also set in the source, see edits).
var flags = []string{
	"-DEXT_PLEDGE_HOST_STATIC", "-DEXT_PLEDGE_HOST_BUILD", "-DEXT_REACTOR_USE_POLL", "-DEXT_CONFINE_NONE",
	"-Dyyjson_align(x)=", "-Dyyjson_inline=", "-Dyyjson_noinline=", "-U__SIZEOF_INT128__",
}

// hostSources are translated besides core_sources on a platform that has the host: the engine's
// session, filesystem, instance and stream code with its POSIX parts, and its library interface
// (ext_pledge_open, _call, _close) with the objects it serves: the store, the registry, trust, package
// run and seal, the execution graph, command scopes and peers. The channel layer (channel_posix.c) is
// replaced by shim/channel_go.c and the Go code in pledge/internal/ccgo. Windows has the core only.
var hostSources = []string{
	"lib/pledge/src/reactor.c", "lib/pledge/src/worker_pool.c", "lib/pledge/src/runtime.c",
	"lib/pledge/src/host.c", "lib/pledge/src/fs_posix.c", "lib/pledge/src/random_posix.c",
	"lib/pledge/src/integrity.c", "lib/pledge/src/instances.c", "lib/pledge/src/streams.c",
	"lib/pledge/src/command_socket.c", "lib/pledge/src/registry.c", "lib/pledge/src/library.c",
	"lib/pledge/src/fs_write_posix.c", "lib/pledge/src/archive.c", "lib/pledge/src/store.c",
	"lib/pledge/src/package_run.c", "lib/pledge/src/package_seal.c", "lib/pledge/src/trust.c",
	"lib/pledge/src/interface.c", "lib/pledge/src/interface_host.c", "lib/pledge/src/interface_graph.c",
	"lib/pledge/src/execution_processes.c", "lib/pledge/src/interface_scope.c",
	"lib/pledge/src/interface_peer.c", "lib/pledge/src/interface_guest.c", "lib/pledge/src/interface_stream.c", "lib/pledge/src/peer_io.c",
	"lib/pledge/src/confine.c", // with no driver: the Go channel starts no confined child
	descriptionSource,
}

// descriptionSource is the library interface's description (lib/pledge/interface.json) as C, which
// describe serves; the translation writes it as CMakeLists.txt does.
const descriptionSource = "interface_description.c"

var hostShims = []string{"shim/channel_go.c", "shim/missing.c"}

// windowsShims are translated on Windows only; see shim/windows.c.
var windowsShims = []string{"shim/windows.c"}

// hasHost reports whether the platform gets the host profile.
func hasHost(goos string) bool { return goos != "windows" }

var coreSources = regexp.MustCompile(`(?s)set\(core_sources\s+([^)]*)\)`)

func generatePlugin(ctx context.Context, log io.Writer, root, out string) (digest string, err error) {
	plugin := filepath.Join(root, "lib", "pledge")
	cmake, err := os.ReadFile(filepath.Join(plugin, "CMakeLists.txt"))
	if err != nil {
		return "", err
	}
	match := coreSources.FindSubmatch(cmake)
	if match == nil {
		return "", fmt.Errorf("core_sources not found in lib/pledge/CMakeLists.txt")
	}
	core := strings.Fields(string(match[1]))
	if len(core) == 0 {
		return "", fmt.Errorf("core_sources is empty")
	}
	for i, source := range core {
		core[i] = path.Join("lib/pledge", source)
	}
	sources := core
	host := hasHost(runtime.GOOS)
	if host {
		sources = slices.Concat(core, hostSources, hostShims)
	}
	if runtime.GOOS == "windows" {
		sources = slices.Concat(core, windowsShims)
	}

	work, err := os.MkdirTemp("", "c2goengine-*")
	if err != nil {
		return "", err
	}
	defer os.RemoveAll(work)
	csrc := filepath.Join(work, "csrc")
	for _, dir := range []string{"lib/pledge/src", "lib/pledge/include", "lib/pledge/vendor", "util/sha256", "util/yyjson"} {
		if err := copyTree(filepath.Join(root, dir), filepath.Join(csrc, dir)); err != nil {
			return "", err
		}
	}
	if err := copyFS(shims, "shim", filepath.Join(csrc, "shim")); err != nil {
		return "", err
	}
	description, err := os.ReadFile(filepath.Join(plugin, "interface.json"))
	if err != nil {
		return "", err
	}
	var described strings.Builder
	described.WriteString("/* Generated from interface.json by c2goengine/tools. */\n#include <stddef.h>\nconst char ext_interface_description[] = {")
	for _, b := range description {
		fmt.Fprintf(&described, "%d,", b)
	}
	described.WriteString("0};\nconst size_t ext_interface_description_len = sizeof ext_interface_description - 1;\n")
	if err := os.WriteFile(filepath.Join(csrc, descriptionSource), []byte(described.String()), 0o644); err != nil {
		return "", err
	}
	for _, e := range edits {
		path := filepath.Join(csrc, filepath.FromSlash(e.file))
		data, err := os.ReadFile(path)
		if err != nil {
			return "", err
		}
		if n := bytes.Count(data, []byte(e.old)); n != 1 {
			return "", fmt.Errorf("%s: %q occurs %d times, want once; the source changed under the translation", e.file, e.old, n)
		}
		if err := os.WriteFile(path, bytes.Replace(data, []byte(e.old), []byte(e.new), 1), 0o644); err != nil {
			return "", err
		}
	}

	// The digest names what the translation is made from: the sources as ccgo sees them (after the
	// edits and with the shims), the flags, and the versions of the translator and its runtime. It
	// does not depend on the platform, so a stale translation is one made from another digest, whatever
	// bytes the platform's headers happen to add to it.
	// Hashed as the same list on every platform, whichever of it a platform translates.
	everything := slices.Concat(core, hostSources, hostShims, windowsShims)
	digest, err = inputsDigest(csrc, everything)
	if err != nil {
		return "", err
	}

	// ccgo type-checks what it writes, so it needs a module that provides the runtime library the
	// output imports: the version the c2goengine module must require.
	if err := prepareTranslationModule(work, "c2goengine/generate"); err != nil {
		return "", err
	}
	if err := checkRuntimeVersion(root, libcVersion); err != nil {
		return "", err
	}

	// ccgo works from the directory it is given and writes that directory's relative paths into its
	// output, so the same sources give the same bytes wherever the copy lives.
	args := []string{"ccgo", "-o", "engine.go", "--package-name", "ccgo",
		"-I", "csrc/shim", "-I", "csrc/lib/pledge/src", "-I", "csrc/lib/pledge/vendor", "-I", "csrc/lib/pledge/include",
		"-I", "csrc/util/sha256", "-I", "csrc/util/yyjson"}
	args = append(args, flags...)
	args = append(args, "-include", "csrc/shim/compat_core.h")
	if host {
		args = append(args, "-include", "csrc/shim/compat.h")
	}
	for _, s := range sources {
		args = append(args, "csrc/"+s)
	}
	if err := runCCGO(ctx, work, args, log); err != nil {
		return "", err
	}
	generated, err := os.ReadFile(filepath.Join(work, "engine.go"))
	if err != nil {
		return "", err
	}
	first, rest, _ := bytes.Cut(generated, []byte("\n"))
	if !bytes.HasPrefix(first, []byte("// Code generated ")) || !bytes.HasSuffix(first, []byte("DO NOT EDIT.")) {
		return "", fmt.Errorf("the output does not start with a generated-code marker")
	}
	// The digest goes on the line after the marker, where pledge/internal/ccgo's tests read it.
	var marked bytes.Buffer
	marked.Write(first)
	marked.WriteString("\n" + inputsMarker + digest + "\n")
	marked.Write(rest)
	if err := ctx.Err(); err != nil {
		return "", err
	}
	if err := os.MkdirAll(filepath.Dir(out), 0o755); err != nil {
		return "", err
	}
	return digest, os.WriteFile(out, marked.Bytes(), 0o644)
}
