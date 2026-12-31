// Package eventstream serves ext.stream/v2: streams of numbered items that are
// kept until the host acknowledges them, so neither a slow host nor a lost
// answer loses one, and that take input and a stop from the host
// (docs/adr-event-streams.md). The host's side is cengine/pledge's Stream.
package eventstream

import (
	"bytes"
	"context"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"slices"
	"sync"
	"time"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/author"
)

const (
	MaxItems      = 256     // items in one batch
	MaxBatchBytes = 1 << 20 // the JSON of a batch's items, and of one item or input
	MaxWait       = time.Second
)

// Contract is ext.stream/v2, and Signal the contract of its ready signal,
// ext.stream.signal/v2, which the guest calls on the host.
func Contract() plugin.ContractRef {
	return plugin.ContractRef{Name: "ext.stream", Version: "v2"}
}
func Signal() plugin.ContractRef {
	return plugin.ContractRef{Name: "ext.stream.signal", Version: "v2"}
}

// ErrFull is TryWrite's when the stream keeps as many items as it may.
var ErrFull = errors.New("event stream is full")

// Work produces one stream, on a goroutine of its own. ctx ends when the host
// stops or closes the stream. After a stop the work may still write what it has
// left, and the host reads it before it learns that the stream stopped.
//
// The stream ends when Work returns: done for nil, stopped if the host asked
// (nil, or the context's error), and failed otherwise. The host sees the code
// and message of a *plugin.RemoteError; any other error is reported only as a
// failure, since its text may be private.
type Work func(ctx context.Context, s *Stream) error

type Options struct {
	Capacity  int    // streams open at once, 1..1024; a finished one counts until it is closed
	MaxItems  int    // items a stream keeps unacknowledged; 0 is 1024
	MaxInputs int    // input a stream keeps until the work takes it; 0 is 64
	MaxBytes  int    // bytes of kept items, and separately of kept input; 0 is 4 MiB, at least 1 MiB
	Lifetime  string // "session" (when empty), "process" or "durable": what the streams outlive
	// Scope derives an authenticated subject from host-owned context or validated
	// domain authority: only the scope that opened a stream reaches it. A
	// caller-controlled string alone is unsafe. OneHost suits a guest with one host.
	Scope func(context.Context, plugin.Request) (string, error)
	// Open checks the parameters and returns the work to start. Its context is the
	// call's, not the stream's. A *plugin.RemoteError reaches the host as it is.
	Open func(ctx context.Context, request plugin.Request, parameters json.RawMessage) (Work, error)
}

// OneHost is the Scope of a guest only its own host can call, such as a child
// process.
func OneHost(context.Context, plugin.Request) (string, error) { return "host", nil }

type state string

const (
	running state = "running"
	done    state = "done"
	stopped state = "stopped"
	failed  state = "failed"
)

// Service holds a guest's event streams.
type Service struct {
	options Options
	signal  func(e *Stream) // tells the host that e has something; not under mu
	work    sync.WaitGroup

	mu      sync.Mutex
	streams map[string]*Stream
	opening int
	closed  bool
}

// Stream is the work's side of one stream. Its methods may be called from any
// goroutine until Work returns.
type Stream struct {
	service *Service
	id      string
	scope   string
	cancel  context.CancelFunc

	// Guarded by service.mu.
	changed   chan struct{} // closed and replaced when something below changes
	host      plugin.ReverseCaller
	items     []json.RawMessage // what the host has not acknowledged
	itemBytes int
	last      int64 // the number of the newest item; items[0] is last-len(items)+1
	inputs    []json.RawMessage
	inBytes   int
	input     int64 // the number of the newest input taken from the host
	state     state
	failure   *plugin.RemoteError
	stopping  bool
	closed    bool
	hungry    bool // the host read to the end: the next change is worth a signal
}

func New(o Options) (*Service, error) {
	if o.MaxItems == 0 {
		o.MaxItems = 1024
	}
	if o.MaxInputs == 0 {
		o.MaxInputs = 64
	}
	if o.MaxBytes == 0 {
		o.MaxBytes = 4 << 20
	}
	if o.Lifetime == "" {
		o.Lifetime = "session"
	}
	if o.Capacity < 1 || o.Capacity > 1024 || o.MaxItems < 0 || o.MaxInputs < 0 || o.MaxBytes < MaxBatchBytes || o.Scope == nil || o.Open == nil ||
		(o.Lifetime != "session" && o.Lifetime != "process" && o.Lifetime != "durable") {
		return nil, plugin.ErrInvalid
	}
	return &Service{options: o, signal: signalHost, streams: map[string]*Stream{}}, nil
}

// Register adds the contract's operations to r, and its signal to what the guest
// may call on the host.
func (s *Service) Register(r *author.Registry) error {
	for _, operation := range []string{"open", "read", "send", "stop", "close"} {
		method := author.Method[json.RawMessage, json.RawMessage]{Contract: Contract(), Operation: plugin.Operation{Name: operation}}
		if err := author.Register(r, method, func(ctx context.Context, request plugin.Request, _ json.RawMessage) (json.RawMessage, error) {
			return s.Invoke(ctx, request)
		}); err != nil {
			return err
		}
	}
	return r.Reverse(plugin.Contract{ContractRef: Signal(), Operations: []plugin.Operation{{Name: "ready"}}})
}

func refused(code, message string) error { return &plugin.RemoteError{Code: code, Message: message} }
func invalid() error                     { return refused("invalid", "invalid stream request") }

// Invoke answers one request of the contract, for a guest that does not use
// author.
func (s *Service) Invoke(ctx context.Context, request plugin.Request) (json.RawMessage, error) {
	scope, err := s.options.Scope(ctx, request.Clone())
	if err != nil || scope == "" || len(scope) > 256 {
		return nil, refused("denied", "stream access denied")
	}
	payload := request.Payload
	if len(payload) == 0 || bytes.TrimSpace(payload)[0] != '{' {
		return nil, invalid()
	}
	var answer any
	switch request.Operation {
	case "open":
		answer, err = s.open(ctx, request, scope)
	case "read":
		answer, err = s.read(ctx, scope, payload)
	case "send":
		answer, err = struct{}{}, s.send(ctx, scope, payload)
	case "stop", "close":
		answer, err = struct{}{}, s.end(ctx, scope, payload, request.Operation == "close")
	default:
		return nil, plugin.ErrUnsupported
	}
	if err != nil {
		return nil, err
	}
	return encode(answer)
}

// encode is compact JSON, with characters as they are.
func encode(value any) (json.RawMessage, error) {
	var b bytes.Buffer
	e := json.NewEncoder(&b)
	e.SetEscapeHTML(false)
	if err := e.Encode(value); err != nil {
		return nil, err
	}
	return bytes.TrimSuffix(b.Bytes(), []byte("\n")), nil
}

// one is one item or input: a JSON value within the batch's bound, that nests no
// deeper than a read's answer can carry (payload, items, item, value).
func one(value any) (json.RawMessage, error) {
	data, err := encode(value)
	if err != nil {
		return nil, fmt.Errorf("%w: %w", plugin.ErrInvalid, err)
	}
	if len(data) > MaxBatchBytes {
		return nil, fmt.Errorf("%w: a stream value is at most 1 MiB", plugin.ErrInvalid)
	}
	var check json.RawMessage
	if err := plugin.Decode(slices.Concat([]byte("[[[["), data, []byte("]]]]")), &check); err != nil {
		return nil, err
	}
	return data, nil
}

func (s *Service) open(ctx context.Context, request plugin.Request, scope string) (any, error) {
	var in struct {
		Parameters json.RawMessage `json:"parameters"`
	}
	if plugin.Decode(request.Payload, &in) != nil || len(in.Parameters) == 0 {
		return nil, invalid()
	}
	var random [24]byte
	if _, err := rand.Read(random[:]); err != nil {
		return nil, err
	}
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return nil, plugin.ErrClosed
	}
	if len(s.streams)+s.opening >= s.options.Capacity {
		s.mu.Unlock()
		return nil, refused("busy", "too many streams are open")
	}
	s.opening++
	s.mu.Unlock()

	var work Work
	err := errors.New("event stream: Open panicked")
	defer func() {
		if err != nil {
			s.mu.Lock()
			s.opening--
			s.mu.Unlock()
		}
	}()
	work, err = s.options.Open(ctx, request.Clone(), in.Parameters)
	if err == nil && work == nil {
		err = plugin.ErrInvalid
	}
	if err == nil {
		err = ctx.Err()
	}
	if err != nil {
		return nil, err
	}
	life, cancel := context.WithCancel(context.WithoutCancel(ctx))
	e := &Stream{service: s, id: hex.EncodeToString(random[:]), scope: scope, cancel: cancel,
		changed: make(chan struct{}), host: plugin.SessionReverseFrom(ctx), state: running}
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		cancel()
		err = plugin.ErrClosed
		return nil, err
	}
	s.opening--
	s.streams[e.id] = e
	s.work.Add(1)
	s.mu.Unlock()
	go func() {
		defer s.work.Done()
		defer cancel()
		e.finish(work(life, e))
	}()
	return struct {
		ID       string `json:"id"`
		Lifetime string `json:"lifetime"`
	}{e.id, s.options.Lifetime}, nil
}

// find is the stream a request names, under s.mu.
func (s *Service) find(ctx context.Context, scope, id string) (*Stream, error) {
	if id == "" || len(id) > 64 {
		return nil, invalid()
	}
	if s.closed {
		return nil, plugin.ErrClosed
	}
	e := s.streams[id]
	if e == nil {
		return nil, refused("not_found", "no such stream")
	}
	if e.scope != scope {
		return nil, refused("denied", "stream access denied")
	}
	if host := plugin.SessionReverseFrom(ctx); host != nil {
		e.host = host // the session that asks is the one to signal
	}
	return e, nil
}

type item struct {
	Seq   int64           `json:"seq"`
	Value json.RawMessage `json:"value"`
}
type batch struct {
	Items []item              `json:"items"`
	State state               `json:"state"`
	Error *plugin.RemoteError `json:"error,omitempty"`
}

func (s *Service) read(ctx context.Context, scope string, payload json.RawMessage) (any, error) {
	var in struct {
		ID     string `json:"id"`
		After  int64  `json:"after"`
		Ack    int64  `json:"ack"`
		Limit  int    `json:"limit"`
		WaitMS int64  `json:"wait_ms"`
	}
	if plugin.Decode(payload, &in) != nil || in.After < 0 || in.Ack < 0 || in.Ack > in.After || in.Limit < 1 || in.Limit > MaxItems ||
		in.WaitMS < 0 || in.WaitMS > MaxWait.Milliseconds() {
		return nil, invalid()
	}
	wait := time.NewTimer(time.Duration(in.WaitMS) * time.Millisecond)
	defer wait.Stop()
	s.mu.Lock()
	defer s.mu.Unlock()
	e, err := s.find(ctx, scope, in.ID)
	if err != nil {
		return nil, err
	}
	if in.After > e.last {
		return nil, invalid()
	}
	if in.After < e.forgotten() {
		return nil, refused("stale", "the position was acknowledged and forgotten")
	}
	if n := in.Ack - e.forgotten(); n > 0 {
		for i := range e.items[:n] {
			e.itemBytes -= len(e.items[i])
			e.items[i] = nil
		}
		e.items = e.items[n:]
		e.change() // the work may be waiting for the room
	}
	for waited := in.WaitMS == 0; e.last <= in.After && e.state == running && !waited; {
		changed := e.changed
		s.mu.Unlock()
		select {
		case <-changed:
		case <-wait.C:
			waited = true
		case <-ctx.Done():
			err = ctx.Err()
		}
		s.mu.Lock()
		if err != nil {
			return nil, err
		}
		if e.closed {
			return nil, refused("not_found", "no such stream")
		}
	}
	if in.After < e.forgotten() { // another read acknowledged it meanwhile
		return nil, refused("stale", "the position was acknowledged and forgotten")
	}
	out := batch{Items: []item{}, State: running}
	size := 0
	for _, value := range e.items[in.After-e.forgotten():] {
		if len(out.Items) == in.Limit || (size > 0 && size+len(value) > MaxBatchBytes) {
			break
		}
		size += len(value)
		out.Items = append(out.Items, item{in.After + int64(len(out.Items)) + 1, value})
	}
	if in.After+int64(len(out.Items)) == e.last {
		out.State, out.Error = e.state, e.failure
		e.hungry = e.state == running
	}
	return out, nil
}

func (s *Service) send(ctx context.Context, scope string, payload json.RawMessage) error {
	var in struct {
		ID    string          `json:"id"`
		Input int64           `json:"input"`
		Value json.RawMessage `json:"value"`
	}
	if plugin.Decode(payload, &in) != nil || in.Input < 1 || len(in.Value) == 0 {
		return invalid()
	}
	value, err := one(in.Value)
	if err != nil {
		return invalid()
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	e, err := s.find(ctx, scope, in.ID)
	switch {
	case err != nil:
		return err
	case in.Input <= e.input:
		return nil // taken already: its answer was lost
	case in.Input != e.input+1:
		return invalid()
	case e.state != running:
		return refused("stale", "the work has ended")
	case !fits(len(e.inputs), e.inBytes, len(value), s.options.MaxInputs, s.options.MaxBytes):
		return refused("busy", "the stream's input is full")
	}
	e.inputs = append(e.inputs, value)
	e.inBytes += len(value)
	e.input = in.Input
	e.change()
	return nil
}

func (s *Service) end(ctx context.Context, scope string, payload json.RawMessage, close bool) error {
	var in struct {
		ID string `json:"id"`
	}
	if plugin.Decode(payload, &in) != nil {
		return invalid()
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	e, err := s.find(ctx, scope, in.ID)
	if err != nil {
		var remote *plugin.RemoteError
		if close && errors.As(err, &remote) && remote.Code == "not_found" {
			return nil // closing twice is not an error
		}
		return err
	}
	if close {
		e.retire()
		return nil
	}
	e.stop()
	return nil
}

// Close closes every stream, refuses new calls, and waits for the work to end.
func (s *Service) Close() error {
	s.mu.Lock()
	s.closed = true
	for _, e := range s.streams {
		e.retire()
	}
	s.mu.Unlock()
	s.work.Wait()
	return nil
}

// fits: the first value always does, as one is bounded alone.
func fits(count, bytes, n, maxCount, maxBytes int) bool {
	return count == 0 || (count < maxCount && bytes+n <= maxBytes)
}

// The methods from here to ID are called under service.mu.

func (e *Stream) forgotten() int64 { return e.last - int64(len(e.items)) }
func (e *Stream) change() {
	close(e.changed)
	e.changed = make(chan struct{})
}
func (e *Stream) stop() {
	if !e.stopping {
		e.stopping = true
		e.cancel()
		e.change()
	}
}
func (e *Stream) retire() {
	if !e.closed {
		delete(e.service.streams, e.id)
		e.closed = true
		e.stop()
		e.change() // also when it had been stopped before
	}
}

// news says that there is something to read, and whether to signal it.
func (e *Stream) news() bool {
	e.change()
	signal := e.hungry && !e.closed
	e.hungry = false
	return signal
}

// ID is what the host names the stream by.
func (e *Stream) ID() string { return e.id }

// Write adds one item: any value that marshals to at most 1 MiB of JSON. While
// the stream keeps as many items as it may, Write waits for the host to
// acknowledge some, so the work slows to the host's pace. It does not end with
// the work's context, since a stopped stream may still be written to:
// plugin.ErrClosed says that the host closed it, and the work should return.
func (e *Stream) Write(value any) error { return e.write(value, true) }

// TryWrite is Write without the wait: ErrFull instead.
func (e *Stream) TryWrite(value any) error { return e.write(value, false) }

func (e *Stream) write(value any, wait bool) error {
	data, err := one(value)
	if err != nil {
		return err
	}
	s := e.service
	s.mu.Lock()
	for {
		if e.closed || e.state != running {
			s.mu.Unlock()
			return plugin.ErrClosed
		}
		if fits(len(e.items), e.itemBytes, len(data), s.options.MaxItems, s.options.MaxBytes) {
			break
		}
		if !wait {
			s.mu.Unlock()
			return ErrFull
		}
		changed := e.changed
		s.mu.Unlock()
		<-changed
		s.mu.Lock()
	}
	e.items = append(e.items, data)
	e.itemBytes += len(data)
	e.last++
	signal := e.news()
	s.mu.Unlock()
	if signal {
		s.signal(e)
	}
	return nil
}

// Input takes the next value the host sent, waiting for one until ctx ends.
// Given the work's context it returns what is left after a stop, and then the
// context's error. plugin.ErrClosed says that the host closed the stream.
func (e *Stream) Input(ctx context.Context) (json.RawMessage, error) {
	s := e.service
	for {
		s.mu.Lock()
		if e.closed {
			s.mu.Unlock()
			return nil, plugin.ErrClosed
		}
		if len(e.inputs) > 0 {
			value := e.inputs[0]
			e.inputs[0] = nil
			e.inputs = e.inputs[1:]
			e.inBytes -= len(value)
			s.mu.Unlock()
			return value, nil
		}
		changed := e.changed
		s.mu.Unlock()
		select {
		case <-changed:
		case <-ctx.Done():
			if err := ctx.Err(); !e.has() {
				return nil, err
			}
		}
	}
}
func (e *Stream) has() bool {
	e.service.mu.Lock()
	defer e.service.mu.Unlock()
	return e.closed || len(e.inputs) > 0
}

func (e *Stream) finish(err error) {
	s := e.service
	s.mu.Lock()
	switch {
	case err == nil && e.stopping, e.stopping && errors.Is(err, context.Canceled):
		e.state = stopped
	case err == nil:
		e.state = done
	default:
		e.state = failed
		e.failure = public(err)
	}
	signal := e.news()
	s.mu.Unlock()
	if signal {
		s.signal(e)
	}
}

// public is what the host may see of a failure.
func public(err error) *plugin.RemoteError {
	var remote *plugin.RemoteError
	if errors.As(err, &remote) {
		copied := *remote
		if (plugin.Response{APIVersion: plugin.APIVersion, ID: "x", Error: &copied}).Validate("x") == nil {
			return &copied
		}
	}
	return &plugin.RemoteError{Code: "failed", Message: "the stream's work failed"}
}

// signalHost calls ready on a goroutine of its own, so the work never waits for
// the host. A signal is a hint: when it fails, the host asks on its timer.
func signalHost(e *Stream) {
	e.service.mu.Lock()
	host := e.host
	e.service.mu.Unlock()
	if host == nil {
		return
	}
	go func() {
		ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		payload, _ := json.Marshal(map[string]string{"id": e.id})
		_, _ = host.Call(ctx, Signal(), "ready", payload)
	}()
}
