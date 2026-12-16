// Package refhost is a host session written in Go, kept only as a test harness: the Go guest
// SDK, the transports and the runtime backends (yaegi, wasm, hashicorp) drive guests through it in
// their own tests, which cannot link the C engine. It is not a production host and no engine is
// compared with it: programs open sessions through the C engine (cengine/pledge and
// cgoengine/pledge/host). It was plugin.Open and plugin.Session until 2026-12-16.
package refhost

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"strconv"
	"sync"
	"time"
)

// Session owns invocation admission and draining. The chosen backend or host
// owns process lifecycle, using pkg/ext-go/cengine/ledger/supervisor or the backend's runtime (such as
// go-plugin). A process restart requires a fresh Session and handshake.
type Session struct {
	descriptor plugin.Descriptor
	backend    plugin.Backend
	authorize  func(context.Context, plugin.Request) error
	timeout    time.Duration
	observer   plugin.Observer
	mu         sync.Mutex
	state      plugin.State
	next       uint64
	active     int
	idle       chan struct{}
	closeOnce  sync.Once
	closeErr   error
	done       chan struct{}
	reverse    *plugin.ReverseOptions
	base       context.Context // session-scoped reverse calls derive from it
	baseCancel context.CancelFunc
	ready      bool                       // the handshake matched
	calls      map[string]context.Context // forward calls in flight, by id
	reverses   int                        // reverse calls in flight
	nextRev    uint64
}

// Open verifies selection before opening a backend, then checks its exact
// handshake. Nil policy callbacks fail closed. No global registry is used.
func Open(ctx context.Context, selected plugin.Descriptor, opts plugin.Options) (*Session, error) {
	selected = selected.Clone()
	if err := plugin.CheckRequirements(selected, opts.Requirements); err != nil {
		return nil, err
	}
	if opts.Verify == nil || opts.Authorize == nil {
		return nil, plugin.ErrDenied
	}
	if opts.Connect == nil || opts.Timeout < 0 {
		return nil, plugin.ErrInvalid
	}
	if opts.Timeout == 0 {
		opts.Timeout = plugin.DefaultTimeout
	}
	if opts.Reverse != nil {
		if err := validateReverse(*opts.Reverse); err != nil {
			return nil, err
		}
	}
	caller := ctx
	ctx, cancel := context.WithTimeout(ctx, opts.Timeout)
	defer cancel()
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	start := time.Now()
	verifyErr := opts.Verify(ctx, selected.Clone())
	observe(ctx, opts.Observer, plugin.Event{Stage: "verify", Identity: selected.Identity}, start, verifyErr)
	if err := verifyErr; err != nil {
		return nil, fmt.Errorf("%w: %w", plugin.ErrDenied, err)
	}
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	start = time.Now()
	base, baseCancel := context.WithCancel(context.WithoutCancel(caller))
	backend, err := opts.Connect(ctx, selected.Clone())
	observe(ctx, opts.Observer, plugin.Event{Stage: "connect", Identity: selected.Identity}, start, err)
	if err != nil {
		baseCancel()
		if backend != nil {
			_ = backend.Close()
		}
		return nil, err
	}
	if backend == nil {
		baseCancel()
		return nil, plugin.ErrInvalid
	}
	idle := make(chan struct{})
	close(idle)
	s := &Session{descriptor: selected, backend: backend, authorize: opts.Authorize, timeout: opts.Timeout, observer: opts.Observer, state: plugin.StateReady, idle: idle, done: make(chan struct{}), reverse: opts.Reverse, base: base, baseCancel: baseCancel, calls: map[string]context.Context{}}
	if rb, ok := backend.(plugin.ReverseBackend); ok && opts.Reverse != nil {
		rb.SetReverse(s)
	}
	start = time.Now()
	actual, err := backend.Handshake(ctx)
	if err == nil {
		err = ctx.Err()
	}
	if err == nil {
		err = plugin.MatchHandshake(selected, actual)
	}
	observe(ctx, opts.Observer, plugin.Event{Stage: "handshake", Identity: selected.Identity}, start, err)
	if err != nil {
		baseCancel()
		return nil, errors.Join(err, backend.Close())
	}
	s.mu.Lock()
	s.ready = true
	s.mu.Unlock()
	return s, nil
}

func (s *Session) Descriptor() plugin.Descriptor { return s.descriptor.Clone() }
func (s *Session) State() plugin.State           { s.mu.Lock(); defer s.mu.Unlock(); return s.state }

// Done is closed once the session's backend has been closed, whether by Close,
// Abort or a failed call. Anything whose lifetime is tied to the session (for
// example an admitted data endpoint) ends when it closes.
func (s *Session) Done() <-chan struct{} { return s.done }

// Call derives identity, surface, deadline, and a fresh correlation ID from
// host state. A payload cannot expand the selected descriptor. Request IDs do
// not supply idempotency, authorization, or automatic retries.
func (s *Session) Call(ctx context.Context, contract plugin.ContractRef, operation string, payload json.RawMessage) (json.RawMessage, error) {
	return s.callProgress(ctx, contract, operation, payload, nil, plugin.CallOptions{})
}

// CallProgress is Call for an operation that declares progress: onProgress
// receives its events while the call runs, on the connection's reader, so it
// must not block. The final result is unchanged. Events beyond the rate limit
// are dropped and counted: the next event carries Dropped, and a last event
// with the remaining count arrives before the call returns. For an operation
// that did not declare progress, onProgress is never called.
func (s *Session) CallProgress(ctx context.Context, contract plugin.ContractRef, operation string, payload json.RawMessage, onProgress func(plugin.Progress), options ...plugin.CallOptions) (json.RawMessage, error) {
	var o plugin.CallOptions
	if len(options) > 0 {
		o = options[0]
	}
	if err := o.Progress.Validate(); err != nil {
		return nil, err
	}
	return s.callProgress(ctx, contract, operation, payload, onProgress, o)
}

func (s *Session) callProgress(ctx context.Context, contract plugin.ContractRef, operation string, payload json.RawMessage, onProgress func(plugin.Progress), options plugin.CallOptions) (result json.RawMessage, callErr error) {
	start := time.Now()
	event := plugin.Event{Stage: "invoke", Identity: s.descriptor.Identity, Contract: contract, Operation: operation}
	defer func() { observe(ctx, s.observer, event, start, callErr) }()
	ctx, cancel := context.WithTimeout(ctx, s.timeout)
	defer cancel()
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	op, err := s.descriptor.Lookup(contract, operation)
	if err != nil {
		return nil, err
	}
	s.mu.Lock()
	if s.state != plugin.StateReady {
		err := plugin.ErrClosed
		if s.state == plugin.StateDraining {
			err = plugin.ErrDraining
		}
		s.mu.Unlock()
		return nil, err
	}
	if s.active == 0 {
		s.idle = make(chan struct{})
	}
	s.active++
	s.next++
	id := strconv.FormatUint(s.next, 10)
	event.RequestID = id
	s.mu.Unlock()
	defer func() {
		s.mu.Lock()
		s.active--
		if s.active == 0 {
			close(s.idle)
		}
		s.mu.Unlock()
	}()
	deadline, _ := ctx.Deadline()
	request := plugin.Request{APIVersion: plugin.APIVersion, ID: id, Plugin: s.descriptor.Identity, Contract: contract, Operation: operation, Surface: op.Surface, Deadline: deadline, Payload: append(json.RawMessage(nil), payload...)}
	// The reverse handlers of this call derive from ctx as the caller gave it,
	// before this session adds its own values, so a host that is itself a plugin
	// still finds its upstream caller there.
	s.mu.Lock()
	s.calls[id] = ctx
	s.mu.Unlock()
	defer func() {
		s.mu.Lock()
		delete(s.calls, id)
		s.mu.Unlock()
	}()
	var sink *callbackSink
	if op.Progress {
		limits := options.Progress.Resolved()
		request.Progress = &limits
		sink = newCallbackSink(limits, onProgress)
		ctx = plugin.WithProgressSink(ctx, sink)
		defer sink.finish()
	}
	if s.reverse != nil {
		ctx = plugin.WithReverse(ctx, reverseCaller{s: s, parent: id})
		ctx = plugin.WithSessionReverse(ctx, reverseCaller{s: s})
	}
	if err := plugin.ValidateRequest(s.descriptor, request); err != nil {
		return nil, &plugin.RemoteError{Code: "invalid_input", Message: err.Error()}
	}
	if err := s.authorize(ctx, request.Clone()); err != nil {
		return nil, fmt.Errorf("%w: %w", plugin.ErrDenied, err)
	}
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	response, err := s.backend.Invoke(ctx, request)
	if err == nil {
		err = ctx.Err()
	}
	// A guest's deadline timer may fire before the host context's timer is
	// scheduled. Do not accept a late response merely because Err is still nil.
	if err == nil && !time.Now().Before(deadline) {
		err = context.DeadlineExceeded
	}
	if err == nil {
		err = response.Validate(id)
	}
	if err != nil {
		s.fail()
		return nil, err
	}
	if response.Error != nil {
		e := *response.Error
		return nil, &e
	}
	return append(json.RawMessage(nil), response.Payload...), nil
}

// Close first rejects new invocations, then drains admitted work. A deadline
// while draining reopens admission without closing the backend. Concurrent
// Close attempts receive ErrDraining. An already closed session is idempotent.
func (s *Session) Close(ctx context.Context) error {
	ctx, cancel := context.WithTimeout(ctx, s.timeout)
	defer cancel()
	if err := ctx.Err(); err != nil {
		return err
	}
	s.mu.Lock()
	switch s.state {
	case plugin.StateClosed, plugin.StateFailed:
		s.mu.Unlock()
		return s.closeBackend()
	case plugin.StateDraining:
		s.mu.Unlock()
		return plugin.ErrDraining
	}
	s.state = plugin.StateDraining
	idle := s.idle
	s.mu.Unlock()
	select {
	case <-ctx.Done():
		s.mu.Lock()
		if s.state == plugin.StateDraining {
			s.state = plugin.StateReady
		}
		s.mu.Unlock()
		return ctx.Err()
	case <-idle:
		s.mu.Lock()
		if s.state == plugin.StateDraining {
			s.state = plugin.StateClosed
		}
		s.mu.Unlock()
		return s.closeBackend()
	}
}

// Abort interrupts the transport immediately. The owning host must separately
// stop any process through its supervisor. It is safe alongside Call or Close.
func (s *Session) Abort() error {
	s.mu.Lock()
	s.state = plugin.StateClosed
	s.mu.Unlock()
	return s.closeBackend()
}
func (s *Session) fail() {
	s.mu.Lock()
	if s.state != plugin.StateClosed {
		s.state = plugin.StateFailed
	}
	s.mu.Unlock()
	_ = s.closeBackend()
}
func (s *Session) closeBackend() error {
	s.closeOnce.Do(func() { s.closeErr = s.backend.Close(); s.baseCancel(); close(s.done) })
	return s.closeErr
}
