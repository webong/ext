//go:build ext_cengine && cgo && (darwin || linux || windows)

// Package pledge (github.com/webong/ext/pkg/ext-go/cgoengine) binds Go to the C host engine.
// Build with -tags ext_cengine and link libext_pledge_host_static. Add the
// ext_cengine_shared tag to link the optional libext_pledge_host shared library.
// The module carries no C: point cgo at the engine a project brought in (ext bundle
// fetch -lib ext_pledge -driver cgo), CGO_CFLAGS=-I<dir>/include and CGO_LDFLAGS=-L<dir>/lib.
package pledge

/*
#cgo CFLAGS: -I${SRCDIR}
#cgo !ext_cengine_shared CFLAGS: -DEXT_PLEDGE_HOST_STATIC
#cgo !ext_cengine_shared LDFLAGS: -lext_pledge_host_static -lpthread -lm
#cgo windows,!ext_cengine_shared LDFLAGS: -lbcrypt -ladvapi32 -lws2_32
#cgo linux,!ext_cengine_shared LDFLAGS: -ldl
#cgo ext_cengine_shared LDFLAGS: -lext_pledge_host
#include "ext_go_bridge.h"
#include <stdlib.h>
*/
import "C"

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/endpoint"
	"math"
	"os"
	"regexp"
	"runtime/cgo"
	"strings"
	"sync"
	"time"
	"unsafe"
)

// CEngine reports whether this build runs on the shared C engine. It is true here and false in the
// pure-Go build (fallback.go), as the package documentation says.
const CEngine = true

type Policy func([]byte) error
type policies struct {
	verify, authorize               Policy
	verifyContext, authorizeContext func(context.Context, []byte) error
	observer                        plugin.Observer
	// verifyErr is what the verify policy returned. The engine knows only that it denied, and the
	// Go session names the stage's event after the policy's own error, so the observer needs it.
	verifyMu  sync.Mutex
	verifyErr error
}

// Host owns one C session. Close cancels; Destroy waits for active calls and
// releases memory. Policy callbacks must not reenter the host.
type Host struct {
	mu             sync.RWMutex
	ptr            *C.ext_pledge_host
	policy         cgo.Handle
	reverse        cgo.Handle // the host's reverse services, zero when none
	reverseSession cgo.Handle // the context of session-scoped reverse calls
	descriptor     plugin.Descriptor
	observer       plugin.Observer // the session's, kept apart from policy, which Destroy deletes
	callTimeout    time.Duration
	backend        *backendBinding
	// beforeDestroy runs once, after Close and before the C host is freed: a
	// registry that holds the host lets go of it there.
	hooksMu       sync.Mutex
	beforeDestroy []func()
}

// onDestroy adds a hook that runs before the C host is freed.
func (h *Host) onDestroy(hook func()) {
	h.hooksMu.Lock()
	h.beforeDestroy = append(h.beforeDestroy, hook)
	h.hooksMu.Unlock()
}

func New(path string, d plugin.Descriptor, verify, authorize Policy) (*Host, error) {
	if verify == nil || authorize == nil {
		return nil, plugin.ErrInvalid
	}
	if err := d.Validate(); err != nil {
		return nil, err
	}
	data, err := json.Marshal(d)
	if err != nil {
		return nil, err
	}
	p := C.CString(path)
	defer C.free(unsafe.Pointer(p))
	// C strings cannot represent embedded NULs.
	for _, c := range path {
		if c == 0 {
			return nil, plugin.ErrInvalid
		}
	}
	h := &Host{policy: cgo.NewHandle(&policies{verify: verify, authorize: authorize}), descriptor: d.Clone()}
	s := C.ext_go_create(p, (*C.uchar)(unsafe.Pointer(&data[0])), C.size_t(len(data)), C.uintptr_t(h.policy), &h.ptr)
	if s != 0 {
		h.policy.Delete()
		return nil, status(s)
	}
	return h, nil
}
func status(s C.ext_pledge_status) error {
	switch s {
	case C.EXT_PLEDGE_OK:
		return nil
	case C.EXT_PLEDGE_INVALID:
		return plugin.ErrInvalid
	case C.EXT_PLEDGE_DENIED:
		return plugin.ErrDenied
	case C.EXT_PLEDGE_MISMATCH:
		return plugin.ErrMismatch
	case C.EXT_PLEDGE_UNSUPPORTED:
		return plugin.ErrUnsupported
	case C.EXT_PLEDGE_NOT_FOUND:
		return plugin.ErrNotFound
	case C.EXT_PLEDGE_AMBIGUOUS:
		return plugin.ErrAmbiguous
	case C.EXT_PLEDGE_DRAINING:
		return plugin.ErrDraining
	case C.EXT_PLEDGE_CLOSED:
		return plugin.ErrClosed
	case C.EXT_PLEDGE_PROTOCOL:
		return plugin.ErrProtocol
	case C.EXT_PLEDGE_EXPIRED:
		return endpoint.ErrExpired
	case C.EXT_PLEDGE_EXISTS:
		return ErrPackageExists
	case C.EXT_PLEDGE_MISSING:
		return fmt.Errorf("a file or directory is missing: %w", os.ErrNotExist)
	case C.EXT_PLEDGE_CANCELED:
		return context.Canceled
	case C.EXT_PLEDGE_TIMEOUT:
		return context.DeadlineExceeded
	}
	return fmt.Errorf("C host: %s", C.GoString(C.ext_pledge_host_status_string(s)))
}
func timeout(ctx context.Context) C.uint32_t {
	d := 30 * time.Second
	if until, ok := ctx.Deadline(); ok {
		d = time.Until(until)
	}
	if d < time.Millisecond {
		return 1
	}
	if d/time.Millisecond > math.MaxUint32 {
		return C.uint32_t(math.MaxUint32)
	}
	return C.uint32_t(d / time.Millisecond)
}

// Each invocation owns its cancellation signal and original Go context handle.
// Joining the signal callback before freeing prevents C pointer lifetime races.
type callScope struct {
	ctx     context.Context
	options C.ext_pledge_call_options
	cancel  *C.ext_pledge_cancel
	value   cgo.Handle
	finish  func()
}

func (h *Host) scope(ctx context.Context) (*callScope, error) {
	h.mu.RLock()
	if h.ptr == nil {
		h.mu.RUnlock()
		return nil, plugin.ErrClosed
	}
	if err := ctx.Err(); err != nil {
		h.mu.RUnlock()
		return nil, err
	}
	duration := h.callTimeout
	if duration == 0 {
		duration = plugin.DefaultTimeout
	}
	ctx, cancelContext := context.WithTimeout(ctx, duration)
	ctx = errorContext(ctx)
	scope := &callScope{ctx: ctx}
	if err := status(C.ext_pledge_cancel_create(&scope.cancel)); err != nil {
		cancelContext()
		h.mu.RUnlock()
		return nil, err
	}
	scope.value = cgo.NewHandle(ctx)
	C.ext_go_call_init(&scope.options, timeout(ctx), scope.cancel, C.uintptr_t(scope.value))
	done := make(chan struct{})
	stop := context.AfterFunc(ctx, func() { C.ext_pledge_cancel_signal(scope.cancel); close(done) })
	scope.finish = func() {
		if !stop() {
			<-done
		}
		C.ext_pledge_cancel_destroy(scope.cancel)
		scope.value.Delete()
		cancelContext()
		h.mu.RUnlock()
	}
	return scope, nil
}
func (h *Host) Start(ctx context.Context) error {
	scope, err := h.scope(ctx)
	if err != nil {
		return err
	}
	defer scope.finish()
	err = scope.result(status(C.ext_pledge_host_start_with_options(h.ptr, &scope.options)))
	if scope.ctx.Err() != nil {
		return scope.ctx.Err()
	}
	return err
}
func (h *Host) CallRaw(ctx context.Context, request []byte) ([]byte, error) {
	if len(request) == 0 {
		return nil, plugin.ErrInvalid
	}
	scope, err := h.scope(ctx)
	if err != nil {
		return nil, err
	}
	defer scope.finish()
	var out C.ext_pledge_buffer
	s := C.ext_pledge_host_invoke_with_options(h.ptr, (*C.uint8_t)(unsafe.Pointer(&request[0])), C.size_t(len(request)), &scope.options, &out)
	defer C.ext_pledge_buffer_free(&out)
	if scope.ctx.Err() != nil {
		return nil, scope.ctx.Err()
	}
	if err := scope.result(status(s)); err != nil {
		return nil, err
	}
	return C.GoBytes(unsafe.Pointer(out.data), C.int(out.len)), nil
}
func (h *Host) Handshake(ctx context.Context) (plugin.Descriptor, error) {
	if err := h.Start(ctx); err != nil {
		return plugin.Descriptor{}, err
	}
	return h.descriptor.Clone(), nil
}
func (h *Host) Invoke(ctx context.Context, r plugin.Request) (plugin.Response, error) {
	b, err := json.Marshal(r)
	if err != nil {
		return plugin.Response{}, err
	}
	b, err = h.CallRaw(ctx, b)
	var resp plugin.Response
	if err == nil {
		err = plugin.Decode(b, &resp)
	}
	return resp, err
}
func (h *Host) Close() error {
	h.mu.RLock()
	defer h.mu.RUnlock()
	if h.ptr != nil {
		C.ext_pledge_host_close(h.ptr)
	}
	if h.backend != nil {
		<-h.backend.closeDone
		h.backend.mu.Lock()
		defer h.backend.mu.Unlock()
		return h.backend.closeErr
	}
	return nil
}
func (h *Host) Destroy() {
	_ = h.Close()
	h.hooksMu.Lock()
	hooks := h.beforeDestroy
	h.beforeDestroy = nil
	h.hooksMu.Unlock()
	for _, hook := range hooks {
		hook()
	}
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.ptr != nil {
		C.ext_pledge_host_destroy(h.ptr)
		h.ptr = nil
		h.policy.Delete()
		if h.reverse != 0 {
			h.reverse.Delete()
			h.reverseSession.Delete()
			h.reverse, h.reverseSession = 0, 0
		}
	}
}
func ValidateJSON(data []byte) error {
	if len(data) == 0 {
		return plugin.ErrInvalid
	}
	return status(C.ext_pledge_host_validate_json((*C.uint8_t)(unsafe.Pointer(&data[0])), C.size_t(len(data))))
}

//export ctxGoPolicy
func ctxGoPolicy(handle C.uintptr_t, kind C.int, data *C.uint8_t, n C.size_t) (result C.int32_t) {
	result = 1
	defer func() {
		if recover() != nil {
			result = 1
		}
	}()
	p := cgo.Handle(handle).Value().(*policies)
	f := p.authorize
	if kind == 0 {
		f = p.verify
	}
	if f(C.GoBytes(unsafe.Pointer(data), C.int(n))) == nil {
		return 0
	}
	return 1
}

var _ plugin.Backend = (*Host)(nil)

// EngineCall runs a pure shared-engine service. Input/output are bounded JSON;
// no plugin is executed and no policy is inferred. See lib/pledge/services.md.
func EngineCall(operation string, input json.RawMessage) (json.RawMessage, error) {
	if len(input) == 0 || strings.IndexByte(operation, 0) >= 0 {
		return nil, plugin.ErrInvalid
	}
	name := C.CString(operation)
	defer C.free(unsafe.Pointer(name))
	var out C.ext_pledge_buffer
	s := C.ext_pledge_services_call(name, (*C.uint8_t)(unsafe.Pointer(&input[0])), C.size_t(len(input)), &out)
	defer C.ext_pledge_buffer_free(&out)
	if err := status(s); err != nil {
		return nil, err
	}
	return C.GoBytes(unsafe.Pointer(out.data), C.int(out.len)), nil
}

// Descriptor returns a detached copy of the immutable selection.
func (h *Host) Descriptor() plugin.Descriptor { return h.descriptor.Clone() }

// Call implements author.Caller using C-generated identity, surface, deadlines
// and correlation IDs. Public domain errors retain their structured details.
func (h *Host) Call(ctx context.Context, contract plugin.ContractRef, operation string, payload json.RawMessage) (json.RawMessage, error) {
	return h.callProgress(ctx, contract, operation, payload, nil, plugin.ProgressLimits{})
}

// callProgress is Call with the progress events of an operation that declares
// them passed to onProgress, within limits (zero fields use the defaults). The
// engine validates and rate-limits the events and delivers them on the calling
// thread, so onProgress runs before this returns and never after.
func (h *Host) callProgress(ctx context.Context, contract plugin.ContractRef, operation string, payload json.RawMessage, onProgress func(plugin.Progress), limits plugin.ProgressLimits) (json.RawMessage, error) {
	start := time.Now()
	// A context that is already done is refused before anything else, as the Go session does.
	if err := ctx.Err(); err != nil {
		h.observeRejected(ctx, contract, operation, start, err)
		return nil, err
	}
	data, err := json.Marshal(struct {
		Contract  plugin.ContractRef `json:"contract"`
		Operation string             `json:"operation"`
		Payload   json.RawMessage    `json:"payload,omitempty"`
	}{contract, operation, payload})
	if err != nil {
		return nil, err
	}
	scope, err := h.scope(ctx)
	if err != nil {
		h.observeRejected(ctx, contract, operation, start, err)
		return nil, err
	}
	defer scope.finish()
	var deliver cgo.Handle
	if onProgress != nil {
		deliver = cgo.NewHandle(onProgress)
		defer deliver.Delete()
	}
	var progress C.ext_pledge_progress_options
	C.ext_go_progress_init(&progress, C.uintptr_t(deliver), C.uint32_t(limits.EventsPerSecond), C.uint32_t(limits.BytesPerSecond))
	var out C.ext_pledge_buffer
	s := C.ext_go_call_progress(h.ptr, (*C.uint8_t)(unsafe.Pointer(&data[0])), C.size_t(len(data)), &scope.options, &progress, &out)
	defer C.ext_pledge_buffer_free(&out)
	if scope.ctx.Err() != nil {
		return nil, scope.ctx.Err()
	}
	if err = scope.result(status(s)); err != nil {
		return nil, err
	}
	var response plugin.Response
	if err = plugin.Decode(C.GoBytes(unsafe.Pointer(out.data), C.int(out.len)), &response); err != nil {
		return nil, err
	}
	if response.Error != nil {
		return nil, response.Error
	}
	return response.Payload, nil
}

var operationName = regexp.MustCompile(`^[a-z0-9][a-z0-9._/-]{0,255}$`)

// eventCode names how a call ended in an observer event, as the Go session names it
// (contract/observe.go); TestSessionObserverEvents holds it to the recorded events.
func eventCode(err error) string {
	if err == nil {
		return "ok"
	}
	var remote *plugin.RemoteError
	if errors.As(err, &remote) && remote != nil && operationName.MatchString(remote.Code) {
		return remote.Code
	}
	switch {
	case errors.Is(err, context.DeadlineExceeded):
		return "deadline_exceeded"
	case errors.Is(err, context.Canceled):
		return "canceled"
	case errors.Is(err, plugin.ErrDenied):
		return "denied"
	case errors.Is(err, plugin.ErrMismatch):
		return "mismatch"
	case errors.Is(err, plugin.ErrInvalid):
		return "invalid"
	case errors.Is(err, plugin.ErrUnsupported):
		return "unsupported"
	case errors.Is(err, plugin.ErrClosed):
		return "closed"
	}
	return "failed"
}

// observeRejected reports a call the binding refuses before the engine sees it (a context
// that is done, a host already destroyed), with the event the Go session gives such a call: no
// request id, and a blank contract or operation when the name is not a valid one.
func (h *Host) observeRejected(ctx context.Context, contract plugin.ContractRef, operation string, start time.Time, err error) {
	if h.observer == nil {
		return
	}
	event := plugin.Event{Stage: "invoke", Identity: h.descriptor.Identity, Contract: contract, Operation: operation}
	if !operationName.MatchString(event.Operation) {
		event.Operation = ""
	}
	if event.Contract.Validate() != nil {
		event.Contract = plugin.ContractRef{}
	}
	event.Duration, event.Code = time.Since(start), eventCode(err)
	h.observer(ctx, event)
}

//export ctxGoProgress
func ctxGoProgress(handle C.uintptr_t, data *C.uint8_t, n C.size_t) {
	defer func() { _ = recover() }()
	var p plugin.Progress
	if plugin.Decode(C.GoBytes(unsafe.Pointer(data), C.int(n)), &p) != nil {
		return
	}
	cgo.Handle(handle).Value().(func(plugin.Progress))(p)
}
