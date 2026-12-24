package graphcall

import (
	"context"
	"encoding/json"
	"errors"
	"io"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/storelayout"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
)

var value = plugin.ContractRef{Name: "example.value", Version: "v1"}

// The test binary is its own provider: EXT_GRAPHCALL_PROVIDER selects how it serves the contract.
func TestMain(m *testing.M) {
	if mode := os.Getenv("EXT_GRAPHCALL_PROVIDER"); mode != "" {
		os.Exit(provide(mode))
	}
	os.Exit(m.Run())
}

func provide(mode string) int {
	descriptor := plugin.Descriptor{
		APIVersion: plugin.APIVersion,
		Identity:   plugin.Identity{ID: os.Getenv("EXT_GRAPHCALL_ID"), Revision: "test-v1", Version: "1.0.0"},
		Contracts:  []plugin.Contract{{ContractRef: value, Operations: []plugin.Operation{{Name: "read"}, {Name: "refuse"}}}},
	}
	if mode == "command" {
		descriptor.Identity = plugin.Identity{ID: os.Getenv("EXT_COMMAND_ID"), Revision: os.Getenv("EXT_COMMAND_REVISION"), Version: os.Getenv("EXT_COMMAND_VERSION")}
	}
	handler := func(_ context.Context, method string, _ json.RawMessage) (any, error) {
		if method == "example.value.refuse" {
			return nil, &plugin.RemoteError{Code: "denied", Message: "not today"}
		}
		return map[string]string{"value": "from " + mode}, nil
	}
	if mode == "command" {
		guest, err := jsonline.NewFuncGuest(descriptor, handler, jsonline.FuncOptions{})
		if err != nil {
			return 1
		}
		conn, err := net.Dial("tcp", os.Getenv("EXT_COMMAND_ADDR"))
		if err != nil {
			return 1
		}
		if _, err := io.WriteString(conn, os.Getenv("EXT_COMMAND_TOKEN")+"\n"); err != nil {
			return 1
		}
		if err := jsonline.ServeGuest(context.Background(), conn, guest); err != nil {
			return 1
		}
		return 0
	}
	if err := jsonline.ServeFunc(context.Background(), descriptor, handler, jsonline.FuncOptions{}); err != nil {
		return 1
	}
	return 0
}

type fixture struct {
	options Options
	trust   func(id string)
}

func newFixture(t *testing.T) fixture {
	t.Helper()
	if runtime.GOOS == "windows" {
		t.Skip("the provider is the test binary and the fixture is POSIX")
	}
	path := os.Getenv("EXT_PLEDGE_LIBRARY")
	if path == "" {
		t.Skip("requires the canonical C engine (EXT_PLEDGE_LIBRARY)")
	}
	native, err := library.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	api, err := library.BindInterface(native, "ext_pledge", 1)
	if err != nil {
		t.Fatal(err)
	}
	lib, err := library.Describe(api)
	if err != nil {
		t.Fatal(err)
	}
	root := t.TempDir()
	t.Setenv("TMPDIR", t.TempDir())
	f := fixture{options: Options{Library: lib, Root: root, Environment: append(os.Environ(), "EXT_PLEDGE_LIBRARY="+path)}}
	f.trust = func(id string) {
		t.Helper()
		var digest string
		if err := lib.Library().Call("store_digest", map[string]any{"root": root, "id": id}, &digest); err != nil {
			t.Fatal(err)
		}
		if err := lib.Library().Call("trust_record", map[string]any{"path": filepath.Join(root, TrustFile), "scope": scope(value), "id": id, "digest": digest}, nil); err != nil {
			t.Fatal(err)
		}
	}
	return f
}

// The ways a provider asks to be started on the command socket.
const (
	stdio            = ""
	socketCommand    = "command"    // a socket command in its ext.command/v1 metadata
	socketEntrypoint = "entrypoint" // the socket transport on its entrypoint
)

// install seals the test binary as a package id that serves example.value/v1, started as socket says.
func (f fixture) install(t *testing.T, id, mode string, socket string) {
	t.Helper()
	self, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	source := t.TempDir()
	executable := filepath.Join(source, "provider")
	data, err := os.ReadFile(self)
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(executable, data, 0o700); err != nil {
		t.Fatal(err)
	}
	manifest := f.seal(t, packagekit.Manifest{
		APIVersion: packagekit.Version,
		Descriptor: plugin.Descriptor{APIVersion: plugin.APIVersion, Identity: plugin.Identity{ID: id, Version: "1.0.0"},
			Contracts: []plugin.Contract{{ContractRef: value, Operations: []plugin.Operation{{Name: "read"}, {Name: "refuse"}}}}},
		Artifacts:   []packagekit.Artifact{{Name: "executable", Path: "provider"}},
		Entrypoints: []packagekit.Entrypoint{{Name: "main", Runtime: packagekit.ExecutableRuntime, Artifact: "executable", Protocols: []string{plugin.APIVersion}, Transport: transport(socket)}},
	}, source)
	manifest.Descriptor.Identity.Revision = "test-v1"
	if socket == socketCommand {
		manifest.Metadata = map[string]json.RawMessage{CommandMetadataKey: json.RawMessage(`{"commands":[{"name":"provider","transport":"socket"}]}`)}
	}
	encoded, err := json.MarshalIndent(manifest, "", "  ")
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(source, storelayout.LegacyManifest), encoded, 0o600); err != nil {
		t.Fatal(err)
	}
	s, err := f.options.Library.Open("store", map[string]any{"root": f.options.Root}, nil)
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	if err := s.Call("install", map[string]any{"source": source}, nil); err != nil {
		t.Fatal(err)
	}
	f.options.Environment = append(f.options.Environment, "EXT_GRAPHCALL_PROVIDER="+mode, "EXT_GRAPHCALL_ID="+id)
}

// seal has the engine seal template for this platform, as cengine/pledge/packages
// does (this module cannot import it).
func (f fixture) seal(t *testing.T, template packagekit.Manifest, root string) packagekit.Manifest {
	t.Helper()
	raw, err := json.Marshal(template)
	if err != nil {
		t.Fatal(err)
	}
	var sealed json.RawMessage
	if err := f.options.Library.Library().Call("package_seal", map[string]any{"manifest": json.RawMessage(raw), "root": root, "os": runtime.GOOS, "arch": runtime.GOARCH}, &sealed); err != nil {
		t.Fatal(err)
	}
	manifest, err := packagekit.Decode(sealed)
	if err != nil {
		t.Fatal(err)
	}
	return manifest
}

func call(t *testing.T, f fixture, operation string) (json.RawMessage, error) {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	return Caller{Options: f.options}.Call(ctx, value, operation, json.RawMessage(`{}`))
}

func TestCallsAnApprovedProviderOverStandardStreams(t *testing.T) {
	f := newFixture(t)
	f.options.Environment = append(f.options.Environment, "EXT_GRAPHCALL_PROVIDER=process", "EXT_GRAPHCALL_ID=example/value")
	f.install(t, "example/value", "process", stdio)
	f.trust("example/value")
	got, err := call(t, f, "read")
	if err != nil {
		t.Fatal(err)
	}
	if string(got) != `{"value":"from process"}` {
		t.Fatalf("result = %s", got)
	}
}

func TestCallsAProviderStartedAsACommand(t *testing.T) {
	f := newFixture(t)
	f.options.Environment = append(f.options.Environment, "EXT_GRAPHCALL_PROVIDER=command")
	f.install(t, "example/command", "command", socketCommand)
	f.trust("example/command")
	got, err := call(t, f, "read")
	if err != nil {
		t.Fatal(err)
	}
	if string(got) != `{"value":"from command"}` {
		t.Fatalf("result = %s", got)
	}
}

func TestCallsAProviderWhoseEntrypointTakesTheSocket(t *testing.T) {
	f := newFixture(t)
	f.options.Environment = append(f.options.Environment, "EXT_GRAPHCALL_PROVIDER=command")
	f.install(t, "example/command", "command", socketEntrypoint)
	f.trust("example/command")
	got, err := call(t, f, "read")
	if err != nil {
		t.Fatal(err)
	}
	if string(got) != `{"value":"from command"}` {
		t.Fatalf("result = %s", got)
	}
}

func transport(socket string) string {
	if socket == socketEntrypoint {
		return packagekit.TransportSocket
	}
	return ""
}

func TestProviderRefusalIsARemoteError(t *testing.T) {
	f := newFixture(t)
	f.options.Environment = append(f.options.Environment, "EXT_GRAPHCALL_PROVIDER=process", "EXT_GRAPHCALL_ID=example/value")
	f.install(t, "example/value", "process", stdio)
	f.trust("example/value")
	_, err := call(t, f, "refuse")
	var remote *plugin.RemoteError
	if !errors.As(err, &remote) || remote.Code != "denied" {
		t.Fatalf("err = %v", err)
	}
}

func TestRefusesWhatIsNotApprovedOrNotThere(t *testing.T) {
	f := newFixture(t)
	if _, err := call(t, f, "read"); !errors.Is(err, ErrNoProvider) {
		t.Fatalf("empty store: %v", err)
	}
	f.install(t, "example/value", "process", stdio)
	if _, err := call(t, f, "read"); !errors.Is(err, ErrNotApproved) {
		t.Fatalf("untrusted: %v", err)
	}
	f.trust("example/value")
	f.install(t, "example/other", "process", stdio)
	f.trust("example/other")
	if _, err := call(t, f, "read"); !errors.Is(err, ErrAmbiguous) {
		t.Fatalf("two approved: %v", err)
	}
}

func TestApprovalIsForTheBytesReviewed(t *testing.T) {
	f := newFixture(t)
	f.options.Environment = append(f.options.Environment, "EXT_GRAPHCALL_PROVIDER=process", "EXT_GRAPHCALL_ID=example/value")
	f.install(t, "example/value", "process", stdio)
	f.trust("example/value")
	// A changed artifact no longer matches the approval.
	if err := os.WriteFile(filepath.Join(f.options.Root, "example", "value", "provider"), []byte("changed"), 0o700); err != nil {
		// The store keys directories by an encoded id; fall back to walking for the artifact.
		matches, _ := filepath.Glob(filepath.Join(f.options.Root, "*", "provider"))
		if len(matches) == 0 {
			t.Skipf("cannot locate the installed artifact: %v", err)
		}
		if err := os.WriteFile(matches[0], []byte("changed"), 0o700); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := call(t, f, "read"); err == nil {
		t.Fatal("a changed package was called")
	}
}
