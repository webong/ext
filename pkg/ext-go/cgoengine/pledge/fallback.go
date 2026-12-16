//go:build !(ext_cengine && cgo && (darwin || linux || windows))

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
	"strings"
)

// The default host uses the canonical C engine through purego. Guest authoring
// and the remaining package helpers retain their language-native APIs.

// CEngine reports whether this build runs on the shared C engine.
const CEngine = true

// Guest serves a descriptor and handler. Destroy is a no-op in this build.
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

// EngineValue runs a pure engine service with a JSON-encoded input and decodes
// the result into output (nil to discard it). See lib/pledge/services.md for the
// operations.
func EngineValue(operation string, input any, output any) error {
	return libraryCall(operation, input, output)
}

// VerifyPackage validates a package manifest (JSON) and checks the artifacts it
// lists under root, in C. The application must protect reviewed files against
// modification and separately establish trust.
func VerifyPackage(manifest []byte, root string) error {
	if len(manifest) == 0 || strings.IndexByte(root, 0) >= 0 || !json.Valid(manifest) {
		return plugin.ErrInvalid
	}
	return libraryCall("package_verify", map[string]any{"manifest": json.RawMessage(manifest), "root": root}, nil)
}

// DirectoryDigest is the digest of every regular file under root.
func DirectoryDigest(root string) (string, error) {
	if strings.IndexByte(root, 0) >= 0 {
		return "", plugin.ErrInvalid
	}
	var out string
	err := libraryCall("directory_digest", map[string]any{"root": root}, &out)
	return out, err
}

// ArtifactDigest returns the digest of one artifact under root, addressed by a
// portable relative path, never following symbolic links: the SHA-256 of a
// file, or for a tree the directory digest of a directory that holds at least
// one file.
func ArtifactDigest(root, path string, tree bool) (string, error) {
	if strings.IndexByte(root, 0) >= 0 || strings.IndexByte(path, 0) >= 0 {
		return "", plugin.ErrInvalid
	}
	var out string
	err := libraryCall("artifact_digest", map[string]any{"root": root, "path": path, "tree": tree}, &out)
	return out, err
}
