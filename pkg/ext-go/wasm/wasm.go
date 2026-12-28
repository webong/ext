// Package wasm binds the wazero runtime to the Ext plugin engine.
package wasm

import (
	"context"

	webwasm "github.com/webong/ext/pkg/ext-go/core/wasm"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
	"github.com/webong/ext/pkg/ext-go/wasm/runtime"
)

const MaxModuleBytes = webwasm.MaxModuleBytes
const DefaultMemoryPages = webwasm.DefaultMemoryPages

type Options = webwasm.Options

// CompilationCache keeps compiled modules, so opening the same module again skips
// compilation: set it in Options.CompilationCache. Share one among the sessions of a
// process and Close it after they have closed.
type CompilationCache = runtime.CompilationCache

// NewCompilationCache returns an empty cache that lives in memory.
func NewCompilationCache() *CompilationCache { return runtime.NewCompilationCache() }

type Backend struct {
	*jsonline.Client
	command *runtime.Command
}

// Open starts a persistent WASI command and binds its raw byte stream to the
// ext.io.pc/v1 JSON-line transport.
// A guest SDK compiles its Wasm ABI guest exports into every wasm32 module, so a WASI
// command may import ext_pledge.reverse without ever calling it: Open provides the
// Wasm ABI's stubs unless opts names its own.
func Open(ctx context.Context, module []byte, opts Options) (*Backend, error) {
	if opts.StubImports == nil {
		opts.StubImports = guestABI.StubImports
	}
	command, err := runtime.Open(ctx, module, opts)
	if err != nil {
		return nil, engineError(err)
	}
	return &Backend{Client: jsonline.NewClient(command), command: command}, nil
}

func (b *Backend) Wait(ctx context.Context) error {
	return engineError(b.command.Wait(ctx))
}

func Profile() plugin.BackendProfile {
	return plugin.BackendProfile{Name: "wasm/wasi-preview1", Protocols: []string{plugin.APIVersion}, Cancellation: "module", ProcessOwner: "wazero", Boundary: plugin.BoundaryRuntime}
}
