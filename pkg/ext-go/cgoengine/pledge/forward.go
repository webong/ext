package pledge

import (
	"context"
	"crypto/sha256"
	"encoding/json"
	native "github.com/webong/ext/pkg/ext-go/cengine/pledge"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/author"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/interop"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/validate/schema"
)

// Sessions are cengine/pledge's, on the engine Default binds through whichever driver the
// program holds. Guest authoring is the Go guest SDK's.

// CEngine reports that sessions run on the C engine; it is always true.
const CEngine = true

// Guest serves a descriptor and handler with the Go guest SDK. Destroy is a no-op.
type Guest struct{ *plugin.Guest }

func NewGuest(d plugin.Descriptor, options plugin.GuestOptions) (*Guest, error) {
	g, err := plugin.NewGuest(d, options)
	if err != nil {
		return nil, err
	}
	return &Guest{g}, nil
}

// Destroy releases the guest. There is nothing native to release in this build.
func (*Guest) Destroy() {}

// NewRegistry returns a typed authoring registry.
func NewRegistry(identity plugin.Identity) (*author.Registry, error) { return author.New(identity) }

// GuestFromRegistry builds a guest from a registry's descriptor and handlers.
func GuestFromRegistry(r *author.Registry, opts author.Options) (*Guest, error) {
	g, err := r.Guest(opts)
	if err != nil {
		return nil, err
	}
	return &Guest{g}, nil
}

// Session is the canonical C host reached through the shared-library driver.
type Session struct{ *native.Session }

func Open(ctx context.Context, d plugin.Descriptor, options plugin.Options) (*Session, error) {
	lib, err := native.Default()
	if err != nil {
		return nil, err
	}
	session, err := lib.Open(ctx, d, options)
	if err != nil {
		return nil, err
	}
	return &Session{session}, nil
}
func OpenProcess(ctx context.Context, d plugin.Descriptor, launch LaunchOptions, options plugin.Options) (*Session, error) {
	return openProcess(ctx, d, launch, options, &Session{})
}
func openProcess(ctx context.Context, d plugin.Descriptor, launch LaunchOptions, options plugin.Options, result *Session) (*Session, error) {
	lib, err := native.Default()
	if err != nil {
		return nil, err
	}
	session, err := lib.OpenProcess(ctx, d, native.Launch{Executable: launch.Executable, Arguments: launch.Arguments, Environment: launch.Environment, Directory: launch.Directory, StderrBytes: launch.StderrBytes}, options)
	if err != nil {
		return nil, err
	}
	result.Session = session
	return result, nil
}

// SHA256 returns the SHA-256 digest of input.
func SHA256(input []byte) [32]byte { return sha256.Sum256(input) }

func ResolveRoute(hosts, guests []plugin.BackendProfile, bridges []interop.Bridge, w interop.Requirements) (interop.Route, error) {
	var out interop.Route
	requirements := map[string]any{"concurrent": w.Concurrent, "nativeStreaming": w.NativeStreaming, "nativeCallbacks": w.NativeCallbacks}
	if w.Boundaries != nil {
		requirements["boundaries"] = w.Boundaries
	}
	err := libraryCall("route.resolve", map[string]any{"hosts": hosts, "guests": guests, "bridges": bridges, "requirements": requirements}, &out)
	return out, err
}
func ValidateSchema(s schema.Schema) error { return libraryCall("schema.validate", s, nil) }
func CheckSchema(s schema.Schema, value json.RawMessage) error {
	if len(value) == 0 {
		return plugin.ErrInvalid
	}
	return libraryCall("schema.check", map[string]any{"schema": s, "value": value}, nil)
}




