package runtime

import (
	"context"
	"crypto/rand"
	"fmt"
	"io"
	"sync"
	"time"

	"github.com/tetratelabs/wazero"
	"github.com/tetratelabs/wazero/api"
	"github.com/tetratelabs/wazero/imports/wasi_snapshot_preview1"
)

func validateABI(a ABI) error {
	if a.Version == 0 || a.MaxMessageBytes == 0 || a.MaxMessageBytes > MaxModuleBytes ||
		a.VersionExport == "" || a.OpenExport == "" || a.CallExport == "" ||
		a.CloseExport == "" || a.AllocateExport == "" || a.FreeExport == "" {
		return ErrInvalid
	}
	return nil
}

// ABIInstance hosts one request/response Wasm ABI guest. Calls are serialized
// because a module instance is single-threaded.
type ABIInstance struct {
	runtime wazero.Runtime
	module  api.Module
	abi     ABI
	handle  uint64
	respPtr uint32
	lenPtr  uint32

	call, closeFn, alloc, free api.Function

	gate   chan struct{}
	closed chan struct{}
	done   chan struct{}
	once   sync.Once
	cancel context.CancelFunc
}

// OpenABI compiles module, validates the configured ABI exports, and opens
// one Wasm ABI guest handle. ctx bounds compilation and startup, not the instance.
func OpenABI(ctx context.Context, module []byte, abi ABI, opts ABIOptions) (*ABIInstance, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if err := validateABI(abi); err != nil {
		return nil, err
	}
	if len(module) == 0 || len(module) > MaxModuleBytes || opts.MemoryLimitPages > 65536 || opts.MaxStderrBytes < 0 {
		return nil, ErrInvalid
	}
	if opts.MemoryLimitPages == 0 {
		opts.MemoryLimitPages = DefaultMemoryPages
	}
	if opts.MaxStderrBytes == 0 {
		opts.MaxStderrBytes = 64 << 10
	}
	if opts.Stderr == nil {
		opts.Stderr = io.Discard
	}
	runtimeCfg, err := runtimeConfig(opts.MemoryLimitPages, opts.CompilationCache)
	if err != nil {
		return nil, err
	}
	runtime := wazero.NewRuntimeWithConfig(ctx, runtimeCfg)
	fail := func(err error) (*ABIInstance, error) {
		_ = runtime.Close(context.Background())
		return nil, err
	}
	if _, err := wasi_snapshot_preview1.Instantiate(ctx, runtime); err != nil {
		return fail(err)
	}
	if err := instantiateStubs(ctx, runtime, abi.StubImports); err != nil {
		return fail(err)
	}
	compiled, err := runtime.CompileModule(ctx, module)
	if err != nil {
		return fail(fmt.Errorf("compile Wasm ABI guest: %w", err))
	}
	exports := compiled.ExportedFunctions()
	if abi.DisallowedExport != "" {
		if _, exists := exports[abi.DisallowedExport]; exists {
			return fail(fmt.Errorf("%w: Wasm ABI guest exports disallowed function %s", ErrUnsupported, abi.DisallowedExport))
		}
	}
	for _, name := range []string{abi.VersionExport, abi.OpenExport, abi.CallExport, abi.CloseExport, abi.AllocateExport, abi.FreeExport} {
		if _, ok := exports[name]; !ok {
			return fail(fmt.Errorf("%w: Wasm ABI guest does not export %s", ErrUnsupported, name))
		}
	}
	config := wazero.NewModuleConfig().WithName("wasm-abi").WithStartFunctions().
		WithStdout(&limitedWriter{writer: opts.Stderr, remaining: opts.MaxStderrBytes}).
		WithStderr(&limitedWriter{writer: opts.Stderr, remaining: opts.MaxStderrBytes}).
		WithSysWalltime().WithSysNanotime().WithRandSource(rand.Reader)
	runCtx, cancel := context.WithCancel(context.Background())
	config = config.WithNanosleep(func(ns int64) {
		timer := time.NewTimer(time.Duration(ns))
		defer timer.Stop()
		select {
		case <-runCtx.Done():
		case <-timer.C:
		}
	})
	moduleInstance, err := runtime.InstantiateModule(runCtx, compiled, config)
	if err != nil {
		cancel()
		return fail(fmt.Errorf("instantiate Wasm ABI guest: %w", err))
	}
	guest := &ABIInstance{
		runtime: runtime, module: moduleInstance, abi: abi, cancel: cancel,
		call: moduleInstance.ExportedFunction(abi.CallExport), closeFn: moduleInstance.ExportedFunction(abi.CloseExport),
		alloc: moduleInstance.ExportedFunction(abi.AllocateExport), free: moduleInstance.ExportedFunction(abi.FreeExport),
		gate: make(chan struct{}, 1), closed: make(chan struct{}), done: make(chan struct{}),
	}
	abort := func(err error) (*ABIInstance, error) {
		cancel()
		return fail(err)
	}
	if abi.InitializeExport != "" {
		if initialize := moduleInstance.ExportedFunction(abi.InitializeExport); initialize != nil {
			if _, err := initialize.Call(ctx); err != nil {
				return abort(fmt.Errorf("initialize Wasm ABI guest: %w", err))
			}
		}
	}
	version, err := moduleInstance.ExportedFunction(abi.VersionExport).Call(ctx)
	if err != nil || len(version) != 1 || uint32(version[0]) != abi.Version {
		return abort(fmt.Errorf("%w: Wasm ABI version is not %d", ErrMismatch, abi.Version))
	}
	opened, err := moduleInstance.ExportedFunction(abi.OpenExport).Call(ctx)
	if err != nil || len(opened) != 1 || opened[0] == 0 {
		return abort(fmt.Errorf("%w: Wasm ABI guest could not open a session", ErrClosed))
	}
	guest.handle = opened[0]
	if guest.respPtr, err = guest.allocate(ctx, abi.MaxMessageBytes); err != nil {
		return abort(err)
	}
	if guest.lenPtr, err = guest.allocate(ctx, 4); err != nil {
		return abort(err)
	}
	return guest, nil
}

func (r *ABIInstance) allocate(ctx context.Context, size uint32) (uint32, error) {
	out, err := r.alloc.Call(ctx, uint64(size))
	if err != nil || len(out) != 1 || uint32(out[0]) == 0 {
		return 0, fmt.Errorf("%w: Wasm ABI guest allocation of %d bytes failed", ErrInvalid, size)
	}
	return uint32(out[0]), nil
}

// Call invokes one application-defined operation and returns its raw status and
// response bytes. The caller owns all protocol encoding and status semantics.
func (r *ABIInstance) Call(ctx context.Context, operation uint32, request []byte) (uint32, []byte, error) {
	if len(request) == 0 || uint32(len(request)) > r.abi.MaxMessageBytes {
		return 0, nil, ErrInvalid
	}
	select {
	case <-ctx.Done():
		return 0, nil, ctx.Err()
	case <-r.closed:
		return 0, nil, ErrClosed
	case r.gate <- struct{}{}:
	}
	defer func() { <-r.gate }()
	select {
	case <-r.closed:
		return 0, nil, ErrClosed
	default:
	}
	return r.callRaw(ctx, operation, request)
}

func (r *ABIInstance) callRaw(ctx context.Context, operation uint32, request []byte) (uint32, []byte, error) {
	size := uint32(len(request))
	ptr, err := r.allocate(ctx, size)
	if err != nil {
		_ = r.Close()
		return 0, nil, err
	}
	memory := r.module.Memory()
	if memory == nil || !memory.Write(ptr, request) {
		_ = r.Close()
		return 0, nil, ErrInvalid
	}
	out, err := r.call.Call(ctx, r.handle, uint64(operation), uint64(ptr), uint64(size), uint64(r.respPtr), uint64(r.abi.MaxMessageBytes), uint64(r.lenPtr))
	if err != nil {
		_ = r.Close()
		if ctxErr := ctx.Err(); ctxErr != nil {
			return 0, nil, ctxErr
		}
		return 0, nil, fmt.Errorf("%w: %v", ErrClosed, err)
	}
	memory = r.module.Memory()
	if _, err := r.free.Call(ctx, uint64(ptr), uint64(size)); err != nil {
		_ = r.Close()
		return 0, nil, err
	}
	if len(out) != 1 || memory == nil {
		_ = r.Close()
		return 0, nil, ErrInvalid
	}
	status := uint32(out[0])
	if status != r.abi.SuccessStatus {
		return status, nil, nil
	}
	length, ok := memory.ReadUint32Le(r.lenPtr)
	if !ok || length > r.abi.MaxMessageBytes {
		_ = r.Close()
		return 0, nil, ErrInvalid
	}
	data, ok := memory.Read(r.respPtr, length)
	if !ok {
		_ = r.Close()
		return 0, nil, ErrInvalid
	}
	return status, append([]byte(nil), data...), nil
}

// Close stops admission and releases the module once an outstanding call exits.
func (r *ABIInstance) Close() error {
	r.once.Do(func() {
		close(r.closed)
		go func() {
			r.cancel()
			r.gate <- struct{}{}
			_, _ = r.closeFn.Call(context.Background(), r.handle)
			_ = r.runtime.Close(context.Background())
			<-r.gate
			close(r.done)
		}()
	})
	return nil
}

// WaitClosed waits for resources to be released after Close.
func (r *ABIInstance) WaitClosed(ctx context.Context) error {
	select {
	case <-ctx.Done():
		return ctx.Err()
	case <-r.done:
		return nil
	}
}

// instantiateStubs provides each stub import, one host module per module name.
func instantiateStubs(ctx context.Context, runtime wazero.Runtime, stubs []StubImport) error {
	modules := map[string]wazero.HostModuleBuilder{}
	var order []string
	for _, stub := range stubs {
		if stub.Module == "" || stub.Name == "" || stub.Params < 0 || stub.Params > 16 {
			return ErrInvalid
		}
		b, ok := modules[stub.Module]
		if !ok {
			b = runtime.NewHostModuleBuilder(stub.Module)
			modules[stub.Module] = b
			order = append(order, stub.Module)
		}
		params := make([]api.ValueType, stub.Params)
		for i := range params {
			params[i] = api.ValueTypeI32
		}
		result := uint64(stub.Result)
		b.NewFunctionBuilder().
			WithGoModuleFunction(api.GoModuleFunc(func(_ context.Context, _ api.Module, stack []uint64) {
				stack[0] = result
			}), params, []api.ValueType{api.ValueTypeI32}).
			Export(stub.Name)
	}
	for _, name := range order {
		if _, err := modules[name].Instantiate(ctx); err != nil {
			return err
		}
	}
	return nil
}

// Reactor is the old name of ABIInstance.
//
// Deprecated: use ABIInstance.
type Reactor = ABIInstance

// OpenReactor is the old name of OpenABI.
//
// Deprecated: use OpenABI.
func OpenReactor(ctx context.Context, module []byte, abi ABI, opts ABIOptions) (*ABIInstance, error) {
	return OpenABI(ctx, module, abi, opts)
}
