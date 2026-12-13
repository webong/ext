// Package peer publishes and consumes bounded Ext capability contracts over
// same-user endpoints on macOS, Linux and Windows. It uses the canonical C ledger
// for leased discovery and the canonical C plugin engine for client sessions.
// A registration and its digest identify a provider generation; application
// policy supplies trust and authorizes each call.
package peer

import (
	"context"
	"fmt"
	"path/filepath"
	"regexp"
	"runtime"

	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	native "github.com/webong/ext/pkg/ext-go/cengine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin"
)

// Supported reports whether this platform implements the same-user peer transport.
func Supported() bool {
	return runtime.GOOS == "darwin" || runtime.GOOS == "linux" || runtime.GOOS == "windows"
}

// Directory uses a caller-selected file ledger. It does not own plugin
// installations, the application, or the lifetime of peers found there.
type Directory struct {
	ledger *ledger.Library
	engine *native.Library
	path   string
}

// NewDirectory selects the file ledger shared by cooperating hosts.
func NewDirectory(lib *ledger.Library, path string) (*Directory, error) {
	if !Supported() {
		return nil, plugin.ErrUnsupported
	}
	if lib == nil || path == "" {
		return nil, fmt.Errorf("%w: peer directory requires a ledger library and path", plugin.ErrInvalid)
	}
	abs, err := filepath.Abs(path)
	if err != nil {
		return nil, err
	}
	return &Directory{ledger: lib, path: abs}, nil
}

func (d *Directory) open(ctx context.Context) (*ledger.NativeStore, error) {
	return d.ledger.OpenStore(ctx, "file", d.path, ledger.Options{})
}

// Advertisement is one ledger registration. Its descriptor requires an exact
// handshake before use. The returned descriptor belongs to the caller.
type Advertisement struct {
	Session    ledger.VertexRef  `json:"session"`
	Socket     string            `json:"socket"`
	Descriptor plugin.Descriptor `json:"descriptor"`
	digest     string
}

// BindingDigest returns the ledger's digest of this complete registration.
func (a Advertisement) BindingDigest() string { return a.digest }

var sessionID = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9._:+/-]{0,255}$`)

func (a Advertisement) valid() bool {
	return len(a.Descriptor.Contracts) == 1 && len(a.Descriptor.Reverse) == 0 && a.Descriptor.Validate() == nil &&
		sessionID.MatchString(a.Session.ID) && a.Session.Namespace != "" && filepath.IsAbs(a.Socket)
}

// Advertisements lists C-validated live registrations without connecting.
func (d *Directory) Advertisements(ctx context.Context) ([]Advertisement, error) {
	var wire []wireAdvertisement
	err := d.exchange(ctx, map[string]any{"mode": "directory"}, map[string]any{"operation": "list"}, &wire)
	out := make([]Advertisement, 0, len(wire))
	for _, a := range wire {
		a.Advertisement.digest = a.Digest
		out = append(out, a.Advertisement)
	}
	return out, err
}

type wireAdvertisement struct {
	Advertisement
	Digest string `json:"binding_digest"`
}

// Selection identifies a complete immutable provider identity and exact
// contract. Operation optionally restricts the session to one declared operation.
// Session can disambiguate two live publications of the same contract.
type Selection struct {
	Identity  plugin.Identity
	Contract  plugin.ContractRef
	Operation string
	Session   ledger.VertexRef
}

func (d *Directory) selectPeer(ctx context.Context, want Selection) (Advertisement, error) {
	selection := map[string]any{"identity": want.Identity, "contract": want.Contract}
	if want.Operation != "" {
		selection["operation"] = want.Operation
	}
	if want.Session != (ledger.VertexRef{}) {
		selection["session"] = want.Session
	}
	var out wireAdvertisement
	err := d.exchange(ctx, map[string]any{"mode": "directory"}, map[string]any{"operation": "select", "selection": selection}, &out)
	out.Advertisement.digest = out.Digest
	return out.Advertisement, err
}

// Verify is the application's policy for selecting a provider before handshake.
// It receives the ledger binding and a copy of the descriptor.
type Verify func(context.Context, Advertisement) error

func (a Advertisement) verify(ctx context.Context, verify Verify) error {
	a.Descriptor = a.Descriptor.Clone()
	if err := verify(ctx, a); err != nil {
		return fmt.Errorf("%w: %w", plugin.ErrDenied, err)
	}
	return ctx.Err()
}

// Discover requires a single reviewed registration and an exact live handshake.
func (d *Directory) Discover(ctx context.Context, want Selection, verify Verify) (Advertisement, error) {
	if verify == nil {
		return Advertisement{}, plugin.ErrDenied
	}
	ad, err := d.selectPeer(ctx, want)
	if err != nil {
		return Advertisement{}, err
	}
	if err := ad.verify(ctx, verify); err != nil {
		return Advertisement{}, err
	}
	backend := d.backend(ad)
	defer backend.Close()
	actual, err := backend.Handshake(ctx)
	if err != nil {
		return Advertisement{}, err
	}
	if err := plugin.MatchHandshake(ad.Descriptor, actual); err != nil {
		return Advertisement{}, err
	}
	return ad, nil
}

type ConnectOptions struct {
	Verify    Verify
	Authorize func(context.Context, plugin.Request) error
}

// Connect opens a C-backed host session for one verified provider generation.
// Closing the session detaches this caller from the provider. Open installed
// packages through the same C engine's plugin/host package alongside Connect.
func (d *Directory) Connect(ctx context.Context, engine *native.Library, want Selection, opts ConnectOptions) (*native.Session, error) {
	if opts.Verify == nil || opts.Authorize == nil {
		return nil, plugin.ErrDenied
	}
	if engine == nil {
		return nil, plugin.ErrInvalid
	}
	bound := *d
	bound.engine = engine
	ad, err := bound.selectPeer(ctx, want)
	if err != nil {
		return nil, err
	}
	return engine.Open(ctx, ad.Descriptor, plugin.Options{
		Verify:  func(ctx context.Context, _ plugin.Descriptor) error { return ad.verify(ctx, opts.Verify) },
		Connect: func(context.Context, plugin.Descriptor) (plugin.Backend, error) { return bound.backend(ad), nil },
		Authorize: func(ctx context.Context, req plugin.Request) error {
			if want.Operation != "" && req.Operation != want.Operation {
				return plugin.ErrDenied
			}
			return opts.Authorize(ctx, req)
		},
		Timeout: callLimit + callMargin,
	})
}
