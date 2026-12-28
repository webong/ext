package wasm

import (
	"context"
	"encoding/json"
	"errors"
	"time"

	webwasm "github.com/webong/ext/pkg/ext-go/core/wasm"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/wasm/runtime"
)

const (
	abiVersion   = 1
	abiHandshake = 1
	abiInvoke    = 2
	abiOK        = 0
	abiInvalid   = 1
	abiClosed    = 2
)

type ABIOptions = webwasm.ABIOptions

var guestABI = webwasm.ABI{
	Version: abiVersion, MaxMessageBytes: plugin.MaxFrameBytes, SuccessStatus: abiOK,
	VersionExport: "ext_pledge_guest_abi_version", OpenExport: "ext_pledge_guest_open",
	CallExport: "ext_pledge_guest_call", CloseExport: "ext_pledge_guest_close",
	AllocateExport: "ext_pledge_guest_alloc", FreeExport: "ext_pledge_guest_free",
	InitializeExport: "_initialize", DisallowedExport: "_start",
	// A Wasm ABI guest may call its host through ext_pledge.reverse
	// (docs/wasm-abi.md); this host carries no reverse calls yet, so it
	// answers 2, unavailable, which the guest reports as reverse_unavailable.
	StubImports: []webwasm.StubImport{{Module: "ext_pledge", Name: "reverse", Params: 5, Result: 2}},
}

type ABIBackend struct {
	guest *runtime.ABIInstance
}

func OpenABI(ctx context.Context, module []byte, opts ABIOptions) (*ABIBackend, error) {
	guest, err := runtime.OpenABI(ctx, module, guestABI, opts)
	if err != nil {
		return nil, engineError(err)
	}
	return &ABIBackend{guest: guest}, nil
}

func (b *ABIBackend) Handshake(ctx context.Context) (plugin.Descriptor, error) {
	ctx, cancel := context.WithTimeout(ctx, plugin.DefaultTimeout)
	defer cancel()
	deadline, _ := ctx.Deadline()
	var descriptor plugin.Descriptor
	data, err := b.exchange(ctx, abiHandshake, struct {
		Deadline time.Time `json:"deadline"`
	}{deadline})
	if err == nil {
		err = plugin.Decode(data, &descriptor)
	}
	if err == nil {
		err = descriptor.Validate()
	}
	if err != nil {
		_ = b.Close()
	}
	return descriptor, err
}

func (b *ABIBackend) Invoke(ctx context.Context, request plugin.Request) (plugin.Response, error) {
	if !request.Deadline.IsZero() {
		var cancel context.CancelFunc
		ctx, cancel = context.WithDeadline(ctx, request.Deadline)
		defer cancel()
	}
	var response plugin.Response
	data, err := b.exchange(ctx, abiInvoke, request)
	if err == nil {
		err = plugin.Decode(data, &response)
	}
	if err == nil {
		err = response.Validate(request.ID)
	}
	if err != nil {
		_ = b.Close()
	}
	return response, err
}

func (b *ABIBackend) exchange(ctx context.Context, operation uint32, value any) ([]byte, error) {
	ctx, cancel := context.WithTimeout(ctx, plugin.DefaultTimeout)
	defer cancel()
	request, err := json.Marshal(value)
	if err != nil {
		return nil, err
	}
	if len(request) == 0 || len(request) > plugin.MaxFrameBytes {
		return nil, plugin.ErrInvalid
	}
	status, response, err := b.guest.Call(ctx, operation, request)
	if err != nil {
		return nil, engineError(err)
	}
	switch status {
	case abiOK:
		return response, nil
	case abiClosed:
		_ = b.Close()
		return nil, plugin.ErrClosed
	case abiInvalid:
		return nil, plugin.ErrInvalid
	default:
		_ = b.Close()
		return nil, errors.New("plugin: Wasm ABI guest call failed")
	}
}

func (b *ABIBackend) Close() error {
	return engineError(b.guest.Close())
}

func (b *ABIBackend) WaitClosed(ctx context.Context) error {
	return engineError(b.guest.WaitClosed(ctx))
}

func ABIProfile() plugin.BackendProfile {
	return plugin.BackendProfile{Name: "wasm/abi", Protocols: []string{plugin.APIVersion}, Cancellation: "module", ProcessOwner: "wazero", Boundary: plugin.BoundaryRuntime}
}

var _ plugin.Backend = (*Backend)(nil)
var _ plugin.Backend = (*ABIBackend)(nil)

// ReactorOptions is the old name of ABIOptions.
//
// Deprecated: use ABIOptions.
type ReactorOptions = ABIOptions

// ReactorBackend is the old name of ABIBackend.
//
// Deprecated: use ABIBackend.
type ReactorBackend = ABIBackend

// OpenReactor is the old name of OpenABI.
//
// Deprecated: use OpenABI.
func OpenReactor(ctx context.Context, module []byte, opts ABIOptions) (*ABIBackend, error) {
	return OpenABI(ctx, module, opts)
}

// ReactorProfile is the old name of ABIProfile.
//
// Deprecated: use ABIProfile.
func ReactorProfile() plugin.BackendProfile { return ABIProfile() }
