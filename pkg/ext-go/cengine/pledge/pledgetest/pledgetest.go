// Package pledgetest holds a binding of lib/pledge to the checks every driver of it passes. A
// driver's test binds the engine through its own transport (purego, cgo or c2go) and calls Run;
// the binding is the same cengine/pledge code each time, so a check that passes on one driver and
// fails on another names a fault in that driver.
//
// The process checks start the test binary as their plugin, so the calling package's TestMain
// must call enginetest.MaybeServeGuest before anything else.
package pledgetest

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	engine "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/plugintest/enginetest"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/inprocess"
)

// Engine is lib as the shared engine checks see it: its services, sessions over a Go transport and
// sessions whose child the engine starts. fixtures is lib/pledge/testdata.
func Engine(name string, lib *pledge.Library, fixtures string) enginetest.Engine {
	return enginetest.Engine{
		Name:     name,
		Call:     lib.EngineCall,
		Fixtures: fixtures,
		Open: func(ctx context.Context, d engine.Descriptor, o engine.Options) (enginetest.Session, error) {
			s, err := lib.Open(ctx, d, o)
			if err != nil {
				return nil, err
			}
			return s, nil
		},
		OpenProcess: func(ctx context.Context, d engine.Descriptor, l enginetest.Launch, o engine.Options) (enginetest.Session, error) {
			s, err := lib.OpenProcess(ctx, d, pledge.Launch{Executable: l.Executable, Environment: l.Environment}, o)
			if err != nil {
				return nil, err
			}
			return s, nil
		},
	}
}

// Run holds lib to every check: the shared engine checks, the registry, the caller's context
// through a session, and running an installed package.
func Run(t *testing.T, name string, lib *pledge.Library) {
	t.Run("Engine", func(t *testing.T) {
		e := Engine(name, lib, fixtures(t))
		for _, c := range enginetest.Checks() {
			if unbound[c.Name] {
				continue
			}
			t.Run(c.Name, func(t *testing.T) { c.Run(t, e) })
		}
	})
	t.Run("RegistryReleasesClosedTargets", func(t *testing.T) { registryReleasesClosedTargets(t, lib) })
	t.Run("SessionPreservesCallerContextAndTransportError", func(t *testing.T) { sessionPreservesCallerContext(t, lib) })
	t.Run("CloseWaitsForTheChild", func(t *testing.T) { closeWaitsForTheChild(t, lib) })
	t.Run("RunPackage", func(t *testing.T) { runPackage(t, lib) })
	t.Run("PackageWriter", func(t *testing.T) { packageWriter(t, lib) })
	t.Run("EventStreams", func(t *testing.T) { eventStreams(t, lib) })
}

// closeWaitsForTheChild cancels a call in flight and closes the session: the address the plugin's
// process held is free at once, so a caller can start the plugin again.
func closeWaitsForTheChild(t *testing.T, lib *pledge.Library) {
	exe, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	probe, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	address := probe.Addr().String()
	probe.Close()
	d := enginetest.ListenDescriptor()
	ctx := context.Background()
	for i := range 10 {
		called := make(chan struct{})
		s, err := lib.OpenProcess(ctx, d, pledge.Launch{Executable: exe, Environment: append(os.Environ(),
			enginetest.GuestEnv+"="+enginetest.ListenGuest, enginetest.ListenEnv+"="+address)}, engine.Options{
			Timeout: 30 * time.Second,
			Verify:  func(context.Context, engine.Descriptor) error { return nil },
			Authorize: func(context.Context, engine.Request) error {
				close(called)
				return nil
			}})
		if err != nil {
			t.Fatalf("round %d: %v", i, err)
		}
		call, cancel := context.WithCancel(ctx)
		go func() {
			<-called
			time.Sleep(20 * time.Millisecond) // the request is with the plugin
			cancel()
		}()
		if _, err := s.Call(call, d.Contracts[0].ContractRef, "plain", nil); !errors.Is(err, context.Canceled) {
			t.Fatalf("round %d: a cancelled call: %v", i, err)
		}
		if err := s.Close(ctx); err != nil {
			t.Fatalf("round %d: close: %v", i, err)
		}
		again, err := net.Listen("tcp", address)
		if err != nil {
			t.Fatalf("round %d: the plugin still holds its address after Close: %v", i, err)
		}
		again.Close()
	}
}

// packageWriter holds the home's writer lock to one owner at a time, creating the home if needed.
func packageWriter(t *testing.T, lib *pledge.Library) {
	home := filepath.Join(t.TempDir(), "home")
	release, err := lib.AcquirePackageWriter(home)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := lib.AcquirePackageWriter(home); !errors.Is(err, pledge.ErrPackageWriterBusy) || !strings.Contains(err.Error(), "writer unavailable") {
		t.Fatalf("second writer: %v", err)
	}
	if err := os.Mkdir(filepath.Join(home, ".package-write.lock"), 0o700); !os.IsExist(err) {
		t.Fatalf("a writer outside the engine did not contend: %v", err)
	}
	if err := release(); err != nil {
		t.Fatal(err)
	}
	if err := release(); err != nil {
		t.Fatalf("second release: %v", err)
	}
	again, err := lib.AcquirePackageWriter(home)
	if err != nil {
		t.Fatal(err)
	}
	if err := again(); err != nil {
		t.Fatal(err)
	}
}

// unbound names the shared checks of what cengine/pledge does not bind yet: the instance manager
// (cgoengine/pledge's Instances binds the C one directly).
var unbound = map[string]bool{"InstanceErrorCausesMatchGo": true, "InstanceObserverEventsMatchGo": true}

// fixtures finds lib/pledge/testdata above the working directory.
func fixtures(t *testing.T) string {
	t.Helper()
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		candidate := filepath.Join(dir, "lib", "pledge", "testdata")
		if info, err := os.Stat(candidate); err == nil && info.IsDir() {
			return candidate
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Skip("lib/pledge/testdata not found above the working directory")
		}
		dir = parent
	}
}

var echo = engine.ContractRef{Name: "fixture.echo", Version: "v1"}

func echoDescriptor() engine.Descriptor {
	return engine.Descriptor{APIVersion: engine.APIVersion, Identity: engine.Identity{ID: "fixture", Revision: "1"},
		Contracts: []engine.Contract{{ContractRef: echo, Operations: []engine.Operation{{Name: "echo"}}}}}
}

func registryReleasesClosedTargets(t *testing.T, l *pledge.Library) {
	r, err := l.NewRegistry()
	if err != nil {
		t.Fatal(err)
	}
	defer r.Close()
	d := echoDescriptor()
	open := func() *pledge.Session {
		g, err := engine.NewGuest(d, engine.GuestOptions{Handler: func(_ context.Context, r engine.Request) (json.RawMessage, error) { return r.Payload, nil }})
		if err != nil {
			t.Fatal(err)
		}
		s, err := l.Open(context.Background(), d, engine.Options{Verify: func(context.Context, engine.Descriptor) error { return nil }, Authorize: func(context.Context, engine.Request) error { return nil }, Connect: func(context.Context, engine.Descriptor) (engine.Backend, error) { return inprocess.New(g) }})
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { _ = s.Abort() })
		return s
	}
	first, second := open(), open()
	if err := r.Register(echo, first); err != nil {
		t.Fatal(err)
	}
	if err := first.Abort(); err != nil {
		t.Fatal(err)
	}
	deadline := time.Now().Add(time.Second)
	for {
		err = r.Register(echo, second)
		if err == nil {
			break
		}
		if !errors.Is(err, pledge.ErrRegistryExists) || time.Now().After(deadline) {
			t.Fatal(err)
		}
		time.Sleep(time.Millisecond)
	}
	if err := r.Unregister(echo); err != nil {
		t.Fatal(err)
	}
}

type contextKey struct{}
type contextBackend struct{ descriptor engine.Descriptor }

func (b contextBackend) Handshake(context.Context) (engine.Descriptor, error) {
	return b.descriptor, nil
}
func (b contextBackend) Close() error { return nil }
func (b contextBackend) Invoke(ctx context.Context, r engine.Request) (engine.Response, error) {
	if ctx.Value(contextKey{}) != "caller" {
		return engine.Response{}, errors.New("backend lost caller context")
	}
	return engine.Response{}, io.EOF
}

func sessionPreservesCallerContext(t *testing.T, l *pledge.Library) {
	d := echoDescriptor()
	var authorized, observed atomic.Bool
	s, err := l.Open(context.Background(), d, engine.Options{
		Verify:  func(context.Context, engine.Descriptor) error { return nil },
		Connect: func(context.Context, engine.Descriptor) (engine.Backend, error) { return contextBackend{d}, nil },
		Authorize: func(ctx context.Context, _ engine.Request) error {
			authorized.Store(ctx.Value(contextKey{}) == "caller")
			return nil
		},
		Observer: func(ctx context.Context, e engine.Event) {
			if e.Stage == "invoke" {
				observed.Store(ctx.Value(contextKey{}) == "caller")
			}
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Abort()
	_, err = s.Call(context.WithValue(context.Background(), contextKey{}, "caller"), echo, "echo", nil)
	if !errors.Is(err, io.EOF) {
		t.Fatalf("transport error lost: %v", err)
	}
	if !authorized.Load() || !observed.Load() {
		t.Fatalf("caller context lost: authorized=%v observed=%v", authorized.Load(), observed.Load())
	}
}

// installed lays out one package of the store by hand: a script as its argv entrypoint.
func installed(t *testing.T, root, id, protocol, script string) {
	t.Helper()
	dir := filepath.Join(root, strings.ReplaceAll(id, "/", "%2f"))
	if err := os.MkdirAll(filepath.Join(dir, "bin"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, "bin", "run"), []byte(script), 0o755); err != nil {
		t.Fatal(err)
	}
	sum := sha256.Sum256([]byte(script))
	manifest := fmt.Sprintf(`{"apiVersion":"ext.io/v1","kind":"package","identity":{"id":%q,"revision":"1"},`+
		`"contracts":[{"name":"example","version":"v1","operations":[{"name":"run"}]}],`+
		`"artifacts":[{"name":"run","path":"bin/run","sha256":%q}],`+
		`"entrypoints":[{"name":"main","runtime":"argv","artifact":"run","protocols":[%q]}]}`, id, hex.EncodeToString(sum[:]), protocol)
	if err := os.WriteFile(filepath.Join(dir, "plugin.json"), []byte(manifest), 0o644); err != nil {
		t.Fatal(err)
	}
}

func runPackage(t *testing.T, lib *pledge.Library) {
	if runtime.GOOS == "windows" {
		t.Skip("scripts are POSIX shell")
	}
	base := t.TempDir()
	packages, home, temp := filepath.Join(base, "packages"), filepath.Join(base, "home"), filepath.Join(base, "temp")
	for _, dir := range []string{packages, home, temp} {
		if err := os.MkdirAll(dir, 0o755); err != nil {
			t.Fatal(err)
		}
	}
	installed(t, packages, "example/ok", "example/1", "#!/bin/sh\nprintf '{\"say\":\"%s %s\"}' \"$1\" \"$FOO\"\necho warn >&2\n")
	installed(t, packages, "example/fail", "example/1", "#!/bin/sh\necho partial\nexit 3\n")
	installed(t, packages, "example/adapter", "ext.adapter/2.0",
		"#!/bin/sh\nfor a in \"$@\"; do printf '%s|' \"$a\"; done\nprintf '%s %s %s %s' \"$EXT_ADAPTER_NAME\" \"$EXT_PROJECT_DIR\" \"$EXT_ADAPTER_VALUE_SPACE\" \"$EXT_PROFILE\"\n")
	trust := filepath.Join(home, ".package-trust.json")
	options := func(id string) pledge.RunOptions {
		return pledge.RunOptions{PackagesRoot: packages, Home: home, ID: id, Trust: &pledge.RunTrust{Path: trust, Scope: "example/v1"},
			Contract: "example", Version: "v1", Protocol: "example/1", Operation: "inventory",
			Environment: []string{"FOO=bar", "PATH=/usr/bin:/bin"}, TempRoot: temp, Timeout: 10 * time.Second, MaxStdout: 4096, MaxStderr: 256}
	}
	code := func(err error) string {
		var c *library.CodeError
		if errors.As(err, &c) {
			return c.Name
		}
		return fmt.Sprint(err)
	}
	if _, err := lib.RunPackage(options("example/ok")); code(err) != "denied" {
		t.Fatalf("an unapproved package ran: %v", err)
	}
	for _, id := range []string{"example/ok", "example/fail", "example/adapter"} {
		var digest string
		if err := lib.Objects().Library().Call("store_digest", map[string]any{"root": packages, "id": id}, &digest); err != nil {
			t.Fatal(err)
		}
		if err := lib.Objects().Library().Call("trust_record", map[string]any{"path": trust, "scope": "example/v1", "id": id, "digest": digest}, nil); err != nil {
			t.Fatal(err)
		}
	}
	got, err := lib.RunPackage(options("example/ok"))
	if err != nil || got.State != pledge.RunOK || got.Exit != 0 || got.Stdout != `{"say":"inventory bar"}` || got.Stderr != "warn\n" {
		t.Fatalf("%+v %v", got, err)
	}
	got, err = lib.RunPackage(options("example/fail"))
	if err != nil || got.State != pledge.RunFailed || got.Exit != 3 || got.Stdout != "partial\n" {
		t.Fatalf("%+v %v", got, err)
	}
	selection := "work"
	adapter := options("example/adapter")
	adapter.Protocol, adapter.Operation = "ext.adapter/2.0", "share"
	adapter.Environment = append(adapter.Environment, "EXT_PROFILE=stale")
	adapter.Adapter = &pledge.AdapterRequest{Selection: &selection, Arguments: []string{"a b"},
		Values: map[string]string{"space": "s"}, Project: "/p"}
	got, err = lib.RunPackage(adapter)
	if err != nil || got.State != pledge.RunOK || got.Stdout != "share|work|--|a b|example/adapter /p s " {
		t.Fatalf("%+v %v", got, err)
	}
	command, err := lib.AdapterCommand(pledge.AdapterCall{Executable: "/a/run", ID: "example/adapter", Version: "2.0",
		Operation: "doctor", Environment: []string{"K=1"}, Adapter: pledge.AdapterRequest{Selection: &selection, Profile: "p"}})
	if err != nil || command.Program != "/a/run" || strings.Join(command.Arguments, " ") != "/a/run doctor work" ||
		strings.Join(command.Environment, " ") != "K=1 EXT_ADAPTER_API=2.0 EXT_ADAPTER_NAME=example/adapter "+
			"EXT_ADAPTER_COMMAND=example/adapter EXT_ADAPTER_REAL_COMMAND= EXT_PROJECT_DIR= EXT_PROFILE=p" {
		t.Fatalf("%+v %v", command, err)
	}
	if left, _ := os.ReadDir(temp); len(left) != 0 {
		t.Fatalf("private copies left: %v", left)
	}
}
