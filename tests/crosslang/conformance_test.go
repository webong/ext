// Package crosslang tests real foreign artifacts built by scripts/plugin-crosslang.sh.
// Ordinary Go-only runs skip these tests; CI requires every artifact explicitly.
package crosslang_test

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	cguest "github.com/webong/ext/pkg/ext-go/cengine/cguest/backend"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/nativego"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/plugintest"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
	"github.com/webong/ext/pkg/ext-go/wasm"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime/pprof"
	"strings"
	"sync"
	"testing"
	"time"
)

func TestForeignMalformedFrames(t *testing.T) {
	for _, language := range []string{"RUST", "ZIG"} {
		t.Run(language, func(t *testing.T) {
			rejectMalformedFrames(t, artifact(t, language+"_GUEST"))
		})
	}
}

// rejectMalformedFrames checks that a guest process fails, writing nothing, on
// every malformed first frame.
func rejectMalformedFrames(t *testing.T, path string) {
	t.Helper()
	data, err := os.ReadFile("../../lib/pledge/testdata/v1/invalid.json")
	if err != nil {
		t.Fatal(err)
	}
	var invalid []string
	if err := json.Unmarshal(data, &invalid); err != nil {
		t.Fatal(err)
	}
	invalid = append(invalid, string([]byte{0xff}), strings.Repeat("[", 66)+"0"+strings.Repeat("]", 66))
	for _, raw := range invalid {
		ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		cmd := exec.CommandContext(ctx, path)
		cmd.Stdin = bytes.NewBufferString(raw + "\n")
		out, err := cmd.Output()
		cancel()
		if err == nil || len(out) != 0 {
			t.Fatalf("malformed input accepted: %q, output %q, error %v", raw, out, err)
		}
	}
}

// warmedCache returns a compilation cache that already holds module. The harness bounds a session
// to 3 s, compilation included, and a WASI guest is opened once per subtest, so without a cache
// each subtest compiles the module again; a large module on a shared runner then spends most of
// the bound there. Compiling once here, outside every session, leaves the sessions to measure the
// protocol.
func warmedCache(t *testing.T, module []byte) *wasm.CompilationCache {
	t.Helper()
	cache := wasm.NewCompilationCache()
	t.Cleanup(func() { _ = cache.Close(context.Background()) })
	ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
	defer cancel()
	b, err := wasm.Open(ctx, module, wasm.Options{CompilationCache: cache})
	if err != nil {
		t.Fatalf("compile the WASI guest: %v", err)
	}
	_ = b.Close()
	wait, stop := context.WithTimeout(context.Background(), 4*time.Second)
	defer stop()
	_ = b.Wait(wait) // closing a running command ends it with an error
	return cache
}

// closeWASIWhenDone ends a WASI guest when the test finishes and fails the test if the guest does
// not stop within four seconds. The failure carries every goroutine's stack: the timeout has been
// seen on hosted macOS runners with the race detector, and the stacks are what say whether the
// wait is on the guest's exit, the pipes to it or the runtime closing. Closing a running command
// ends it with an error, so only the deadline counts as a failure.
func closeWASIWhenDone(t *testing.T, b *wasm.Backend) {
	t.Helper()
	t.Cleanup(func() {
		_ = b.Close()
		ctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
		defer cancel()
		err := b.Wait(ctx)
		if ctx.Err() != nil {
			var stacks bytes.Buffer
			_ = pprof.Lookup("goroutine").WriteTo(&stacks, 2)
			t.Errorf("WASI cleanup: %v\n%s", err, stacks.String())
		}
	})
}

func artifact(t *testing.T, name string) string {
	t.Helper()
	p := os.Getenv("EXT_" + name)
	if p == "" {
		if os.Getenv("EXT_CROSSLANG_REQUIRED") == "1" {
			t.Fatalf("EXT_%s is required", name)
		}
		t.Skip("set EXT_" + name + " or run scripts/plugin-crosslang.sh")
	}
	p, err := filepath.Abs(p)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(p); err != nil {
		t.Fatal(err)
	}
	return p
}

type processConn struct {
	io.Reader
	io.Writer
	read  io.Closer
	write io.Closer
	cmd   *exec.Cmd
	once  sync.Once
}

// Close kills the guest before it closes the pipes, as the engine's own process host does
// (engine/plugin/plugintest/refhost/process). On Windows a pipe is not pollable, so closing the read end waits for the
// client's pending Read to return; that Read returns only once the guest writes or exits. Closing
// first therefore hung until the test timed out whenever a call was abandoned mid-read (the
// late-call-fails case). Killing first ends the guest, which ends the Read.
func (p *processConn) Close() error {
	p.once.Do(func() { _ = p.cmd.Process.Kill(); _ = p.write.Close(); _ = p.read.Close(); _ = p.cmd.Wait() })
	return nil
}
func process(path string) (plugin.Backend, error) {
	cmd := exec.Command(path)
	in, err := cmd.StdinPipe()
	if err != nil {
		return nil, err
	}
	out, err := cmd.StdoutPipe()
	if err != nil {
		_ = in.Close()
		return nil, err
	}
	if err = cmd.Start(); err != nil {
		_ = in.Close()
		_ = out.Close()
		return nil, err
	}
	return jsonline.NewClient(&processConn{Reader: out, Writer: in, read: out, write: in, cmd: cmd}), nil
}

// sharedBackend opens a dynamic library through the cshared ABI and closes it
// with the test.
func sharedBackend(t *testing.T, path string) func(context.Context) (plugin.Backend, error) {
	return func(ctx context.Context) (plugin.Backend, error) {
		b, err := cguest.Open(ctx, path)
		if err != nil {
			return nil, err
		}
		t.Cleanup(func() {
			_ = b.Close()
			ctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
			defer cancel()
			if err := b.WaitClosed(ctx); err != nil {
				t.Error(err)
			}
		})
		return b, nil
	}
}

// TestRustWasmABIGuest runs the conformance suite against the Rust SDK's shared
// guest compiled to a Wasm ABI guest, hosted by wasm.OpenABI: the C ABI
// plus ext_pledge_guest_alloc/ext_pledge_guest_free (docs/wasm-abi.md). The artifact
// is optional unless scripts/plugin-crosslang.sh sets EXT_WASM_REQUIRED=1.
// A Wasm ABI guest that calls its host (pkg/ext-rust/examples/wasm_reverse.rs) loads
// on wazero, which provides ext_pledge.reverse but carries no reverse calls: the
// guest is told reverse_unavailable (docs/wasm-abi.md).
func TestRustWasmABIGuestCallingItsHostLoadsOnWazero(t *testing.T) {
	if os.Getenv("EXT_RUST_WASM_REVERSE_GUEST") == "" && os.Getenv("EXT_WASM_REQUIRED") != "1" {
		t.Skip("set EXT_RUST_WASM_REVERSE_GUEST to the wasm32-wasip1 build of the Rust wasm_reverse example")
	}
	module, err := os.ReadFile(artifact(t, "RUST_WASM_REVERSE_GUEST"))
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	b, err := wasm.OpenABI(ctx, module, wasm.ABIOptions{})
	if err != nil {
		t.Fatal(err)
	}
	defer func() { _ = b.Close() }()
	d, err := b.Handshake(ctx)
	if err != nil {
		t.Fatal(err)
	}
	ref := plugin.ContractRef{Name: "wasm.test", Version: "v1"}
	response, err := b.Invoke(ctx, plugin.Request{APIVersion: plugin.APIVersion, ID: "1", Plugin: d.Identity, Contract: ref,
		Operation: "ask", Deadline: time.Now().Add(10 * time.Second), Payload: []byte(`{"operation":"sign"}`)})
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(string(response.Payload), `"code":"reverse_unavailable"`) {
		t.Fatalf("payload %s, want a reverse_unavailable refusal", response.Payload)
	}
}

func TestRustWasmABIGuest(t *testing.T) {
	if os.Getenv("EXT_RUST_WASM_GUEST") == "" && os.Getenv("EXT_WASM_REQUIRED") != "1" {
		t.Skip("set EXT_RUST_WASM_GUEST to the wasm32-wasip1 build of the Rust shared example")
	}
	module, err := os.ReadFile(artifact(t, "RUST_WASM_GUEST"))
	if err != nil {
		t.Fatal(err)
	}
	// Compiled once, before any session's deadline runs, as warmedCache does for a WASI guest.
	cache := wasm.NewCompilationCache()
	t.Cleanup(func() { _ = cache.Close(context.Background()) })
	warm, cancel := context.WithTimeout(context.Background(), 60*time.Second)
	defer cancel()
	first, err := wasm.OpenABI(warm, module, wasm.ABIOptions{CompilationCache: cache})
	if err != nil {
		t.Fatalf("compile the Wasm ABI guest: %v", err)
	}
	_ = first.Close()
	runGuestConformance(t, func(ctx context.Context) (plugin.Backend, error) {
		b, err := wasm.OpenABI(ctx, module, wasm.ABIOptions{CompilationCache: cache})
		if err != nil {
			return nil, err
		}
		t.Cleanup(func() {
			_ = b.Close()
			ctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
			defer cancel()
			if err := b.WaitClosed(ctx); err != nil {
				t.Error(err)
			}
		})
		return b, nil
	})
}

// javaGuest returns the launcher scripts/ext-android.sh builds, or skips. Java is
// optional so ordinary runs need no JDK; the script sets EXT_JAVA_REQUIRED=1.
func javaGuest(t *testing.T) string {
	t.Helper()
	if os.Getenv("EXT_JAVA_GUEST") == "" && os.Getenv("EXT_JAVA_REQUIRED") != "1" {
		t.Skip("set EXT_JAVA_GUEST to the launcher built by scripts/ext-android.sh")
	}
	return artifact(t, "JAVA_GUEST")
}

// TestJavaJSONLineGuest runs the conformance suite against the Java guest
// process from pkg/ext-android, over the JSON-line transport.
func TestJavaJSONLineGuest(t *testing.T) {
	p := javaGuest(t)
	runGuestConformance(t, func(context.Context) (plugin.Backend, error) { return process(p) })
}

func TestJavaMalformedFrames(t *testing.T) {
	rejectMalformedFrames(t, javaGuest(t))
}

// TestSwiftSharedGuest runs the conformance suite against the fixture that
// pkg/ext-darwin builds, through the same cshared ABI the other languages use.
//
// Swift builds only on Apple platforms, so the artifact is optional elsewhere:
// scripts/plugin-crosslang.sh sets EXT_SWIFT_REQUIRED=1 on macOS.
func TestSwiftSharedGuest(t *testing.T) {
	if os.Getenv("EXT_SWIFT_SHARED") == "" && os.Getenv("EXT_SWIFT_REQUIRED") != "1" {
		t.Skip("set EXT_SWIFT_SHARED to the library built by pkg/ext-darwin")
	}
	runGuestConformance(t, sharedBackend(t, artifact(t, "SWIFT_SHARED")))
}

func TestForeignGuests(t *testing.T) {
	for _, language := range []string{"RUST", "ZIG"} {
		t.Run(language, func(t *testing.T) {
			t.Run("jsonline", func(t *testing.T) {
				p := artifact(t, language+"_GUEST")
				runGuestConformance(t, func(context.Context) (plugin.Backend, error) { return process(p) })
			})
			t.Run("cshared", func(t *testing.T) {
				runGuestConformance(t, sharedBackend(t, artifact(t, language+"_SHARED")))
			})
			t.Run("wasi", func(t *testing.T) {
				data, err := os.ReadFile(artifact(t, language+"_WASM"))
				if err != nil {
					t.Fatal(err)
				}
				cache := warmedCache(t, data)
				runGuestConformance(t, func(ctx context.Context) (plugin.Backend, error) {
					b, err := wasm.Open(ctx, data, wasm.Options{CompilationCache: cache})
					if err != nil {
						return nil, err
					}
					closeWASIWhenDone(t, b)
					return b, nil
				})
			})
		})
	}
}

// TestForeignHosts runs the hosts a language implements itself against Go guests. Zig's
// host.zig is its own; Rust hosts on the C engine (ext-io's pledge module, tested in its crate).
func TestForeignHosts(t *testing.T) {
	for _, language := range []string{"ZIG"} {
		t.Run(language, func(t *testing.T) {
			host := artifact(t, language+"_HOST")
			shared := artifact(t, "GO_SHARED")
			ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
			defer cancel()
			if out, err := exec.CommandContext(ctx, host, shared).CombinedOutput(); err != nil {
				t.Fatalf("foreign host: %v\n%s", err, out)
			}
			cmd := exec.CommandContext(ctx, host, "--stdio")
			in, err := cmd.StdinPipe()
			if err != nil {
				t.Fatal(err)
			}
			out, err := cmd.StdoutPipe()
			if err != nil {
				t.Fatal(err)
			}
			if err = cmd.Start(); err != nil {
				t.Fatal(err)
			}
			g, err := plugintest.Guest()
			if err != nil {
				t.Fatal(err)
			}
			conn := &duplex{Reader: out, Writer: in, read: out, write: in}
			if err := jsonline.ServeGuest(ctx, conn, g); err != nil {
				t.Error(err)
			}
			if err := cmd.Wait(); err != nil {
				t.Error(err)
			}
		})
	}
}

type duplex struct {
	io.Reader
	io.Writer
	read  io.Closer
	write io.Closer
}

func (d *duplex) Close() error { return errors.Join(d.read.Close(), d.write.Close()) }

func TestNativeGoGuest(t *testing.T) {
	path := artifact(t, "GO_NATIVE")
	runGuestConformance(t, func(ctx context.Context) (plugin.Backend, error) { return nativego.Open(ctx, path) })
}

// TestFramesGuests runs the frames suite (progress events and reverse calls, see
// docs/plugin-guest-frames.md) on every guest that implements it. The Go reference
// guest is always built by scripts/plugin-crosslang.sh; a language joins by setting
// EXT_<NAME>_FRAMES_GUEST to a process that serves the descriptor in
// lib/pledge/testdata/v1/frames-descriptor.json (or EXT_<NAME>_FRAMES_WASM to a WASI
// command that does). A guest is concurrent when it can serve a request while it waits
// for the host's answer (a thread or an event loop); one that cannot answers the
// operations that need it with the error "unsupported". EXT_FRAMES_REQUIRED lists
// (separated by spaces or commas) the guests that must be present, as GO, RUST,
// RUST_INLINE or RUST_WASI.
func TestFramesGuests(t *testing.T) {
	required := func(name string) bool {
		for _, r := range strings.FieldsFunc(os.Getenv("EXT_FRAMES_REQUIRED"), func(c rune) bool { return c == ' ' || c == ',' }) {
			if r == name {
				return true
			}
		}
		return false
	}
	for _, g := range []struct {
		name       string
		concurrent bool
	}{
		{"GO", true},
		{"RUST", true},
		{"RUST_INLINE", false},
		{"TS", true},
		{"JAVA", true},
		{"SWIFT", true},
		{"PYTHON", false},
		{"ZIG", false},
	} {
		t.Run(g.name, func(t *testing.T) {
			variable := g.name + "_FRAMES_GUEST"
			if os.Getenv("EXT_"+variable) == "" && !required(g.name) {
				t.Skip("set EXT_" + variable + " to a guest process that serves the frames descriptor")
			}
			path := artifact(t, variable)
			runFrames(t, func(context.Context) (plugin.Backend, error) { return process(path) }, path, plugintest.FramesOptions{Concurrent: g.concurrent})
		})
	}
	// A WebAssembly command speaks JSON lines through the same client as a process,
	// without threads.
	for _, g := range []string{"RUST", "ZIG"} {
		t.Run(g+"_WASI", func(t *testing.T) {
			variable := g + "_FRAMES_WASM"
			if os.Getenv("EXT_"+variable) == "" && !required(g+"_WASI") {
				t.Skip("set EXT_" + variable + " to a WASI command that serves the frames descriptor")
			}
			data, err := os.ReadFile(artifact(t, variable))
			if err != nil {
				t.Fatal(err)
			}
			cache := warmedCache(t, data)
			runFrames(t, func(ctx context.Context) (plugin.Backend, error) {
				b, err := wasm.Open(ctx, data, wasm.Options{CompilationCache: cache})
				if err != nil {
					return nil, err
				}
				closeWASIWhenDone(t, b)
				return b, nil
			}, "", plugintest.FramesOptions{Concurrent: false})
		})
	}
}
