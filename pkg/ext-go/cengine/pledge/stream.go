package pledge

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"math"
	"sync"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	engine "github.com/webong/ext/pkg/ext-go/engine/plugin"
)

var streamSignal = engine.ContractRef{Name: "ext.stream.signal", Version: "v2"}

var (
	// ErrStreamFull: the guest holds as much input as it may until its work takes some.
	ErrStreamFull = errors.New("the stream's input is full")
	// ErrStreamEnded: the work has ended, so it takes no more input.
	ErrStreamEnded = errors.New("the stream's work has ended")
)

// StreamOptions are a stream's timings; zero values are the engine's defaults.
type StreamOptions struct {
	CallTimeout time.Duration // what each call to the guest may take, at least 2 s; 0 is 30 s
	Poll        time.Duration // how long a read waits for a signal before it asks again; 0 is 5 s
}

// StreamPosition is what to keep to read a stream on later. A host that stores
// items keeps the number of the last one it stored as After, not the last one read.
type StreamPosition struct {
	ID       string `json:"id"`
	Lifetime string `json:"lifetime,omitempty"` // "session", "process" or "durable"; empty for a resumed stream
	After    int64  `json:"after"`
	Input    int64  `json:"input"`
}

// StreamItem is one item; Seq counts from 1 without a gap.
type StreamItem struct {
	Seq   int64           `json:"seq"`
	Value json.RawMessage `json:"value"`
}

// StreamBatch is what a read returns. State is "running", "done", "stopped" or
// "failed" (with Error); the last three come with or after the last item.
type StreamBatch struct {
	Items []StreamItem        `json:"items"`
	State string              `json:"state"`
	Error *engine.RemoteError `json:"error,omitempty"`
}

// Ended reports whether nothing follows the batch.
func (b StreamBatch) Ended() bool { return b.State != "running" }

// Stream is the host's side of one ext.stream/v2 stream of a guest
// (docs/adr-event-streams.md; a Go guest serves them with
// engine/plugin/guest/eventstream). Its methods may be used from several
// goroutines; a Send or Stop goes through while a Read waits.
type Stream struct {
	session *Session
	object  *library.Object
	done    chan struct{}

	mu      sync.Mutex
	waiting map[int64]chan outcome
	closed  bool
}

type outcome struct {
	Code   string          `json:"code"`
	Result json.RawMessage `json:"result"`
}

// OpenStream starts a stream of the guest. parameters is any JSON value the
// guest opens one with; empty is null. When the guest refuses, the error is its
// *engine.RemoteError.
func (s *Session) OpenStream(ctx context.Context, parameters json.RawMessage, o StreamOptions) (*Stream, error) {
	if len(parameters) == 0 {
		parameters = json.RawMessage("null")
	}
	return s.stream(ctx, map[string]any{"parameters": parameters}, o)
}

// ResumeStream reads on after a position, on this session or a new one. When the
// stream did not survive, the first Read is engine.ErrNotFound.
func (s *Session) ResumeStream(ctx context.Context, at StreamPosition, o StreamOptions) (*Stream, error) {
	return s.stream(ctx, map[string]any{"id": at.ID, "after": at.After, "input": at.Input}, o)
}

func (s *Session) stream(ctx context.Context, config map[string]any, o StreamOptions) (*Stream, error) {
	if o.CallTimeout < 0 || o.Poll < 0 {
		return nil, engine.ErrInvalid
	}
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	config["host"] = s.host.Handle()
	if o.CallTimeout > 0 {
		config["call_timeout_ms"] = milliseconds(o.CallTimeout)
	}
	if o.Poll > 0 {
		config["poll_ms"] = milliseconds(o.Poll)
	}
	object, err := s.library.api.Open("stream", config, nil)
	if err != nil {
		if codeName(err) == "not_found" { // the host's handle is gone
			return nil, engine.ErrClosed
		}
		return nil, engineError(err)
	}
	stream := &Stream{session: s, object: object, done: make(chan struct{}), waiting: map[int64]chan outcome{}}
	go stream.collect()
	var started struct {
		Error *engine.RemoteError `json:"error"`
	}
	err = stream.call(ctx, "start", nil, &started)
	if err == nil && started.Error != nil {
		err = started.Error
	}
	if err != nil {
		stream.Detach()
		return nil, err
	}
	return stream, nil
}

func milliseconds(d time.Duration) int64 { return min(max(d.Milliseconds(), 1), math.MaxUint32) }

// collect hands each finished operation to the call that waits for it.
func (s *Stream) collect() {
	defer close(s.done)
	for {
		var finished []struct {
			ID int64 `json:"id"`
			outcome
		}
		if err := s.object.Call("results", map[string]any{"timeout_ms": 60000}, &finished); err != nil {
			return
		}
		s.mu.Lock()
		for _, f := range finished {
			if waiting := s.waiting[f.ID]; waiting != nil {
				waiting <- f.outcome
				delete(s.waiting, f.ID)
			}
		}
		s.mu.Unlock()
	}
}

// call runs an operation on the engine's worker pool, so that ctx can end it. It
// returns what the operation came to even then: a read that ended with items
// has moved the position past them.
func (s *Stream) call(ctx context.Context, op string, in, out any) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	if in == nil {
		in = struct{}{}
	}
	var submitted struct {
		ID int64 `json:"id"`
	}
	answer := make(chan outcome, 1)
	s.mu.Lock() // so collect cannot see the outcome before it is waited for
	err := engine.ErrClosed
	if !s.closed {
		err = s.object.Call("submit", map[string]any{"op": op, "input": in}, &submitted)
	}
	if err == nil {
		s.waiting[submitted.ID] = answer
	}
	s.mu.Unlock()
	if err != nil {
		if codeName(err) == "not_found" {
			return engine.ErrClosed
		}
		return engineError(err)
	}
	canceled := ctx.Done()
	for {
		select {
		case got := <-answer:
			return s.settle(ctx, op, got, out)
		case <-canceled:
			_ = s.object.Call("cancel", map[string]any{"id": submitted.ID}, nil)
			canceled = nil
		case <-s.done:
			select {
			case got := <-answer:
				return s.settle(ctx, op, got, out)
			default:
				return engine.ErrClosed
			}
		}
	}
}

func (s *Stream) settle(ctx context.Context, op string, got outcome, out any) error {
	switch got.Code {
	case "ok":
		if out != nil {
			return json.Unmarshal(got.Result, out)
		}
		return nil
	case "canceled":
		if err := ctx.Err(); err != nil {
			return err
		}
	case "capacity":
		if op == "send" {
			return ErrStreamFull
		}
	case "sequence":
		if op == "send" {
			return ErrStreamEnded
		}
	}
	s.session.ended()
	err := fmt.Errorf("stream %s: %s", op, got.Code)
	if sentinel := codeErrors[got.Code]; sentinel != nil {
		err = fmt.Errorf("stream %s: %w", op, sentinel)
	}
	return err
}

// Read returns the items after the last ones read, at most limit of them (0 is
// 256), waiting until there are any, the stream has ended or ctx is done. After
// a failure the same Read gets the same items.
func (s *Stream) Read(ctx context.Context, limit int) (StreamBatch, error) {
	in := map[string]any{"timeout_ms": uint32(math.MaxInt32)}
	if limit != 0 {
		in["limit"] = limit
	}
	for {
		var batch StreamBatch
		if err := s.call(ctx, "read", in, &batch); err != nil || len(batch.Items) > 0 || batch.Ended() {
			return batch, err
		}
	}
}

// Ack says that every item up to seq is stored, so the guest may forget them. It
// is told with the next Read. The guest stops producing once it keeps as many
// items as it allows, so a host that never acknowledges stalls the work.
func (s *Stream) Ack(seq int64) error {
	return s.direct("ack", map[string]any{"seq": seq}, nil)
}

// Send gives the work one input: any value that marshals to JSON. It is
// ErrStreamFull or ErrStreamEnded when the guest does not take it. After any
// other failure, sending the same value again has no second effect.
func (s *Stream) Send(ctx context.Context, value any) error {
	return s.call(ctx, "send", map[string]any{"value": value}, nil)
}

// Stop asks the work to end. What it still produces is read as before.
func (s *Stream) Stop(ctx context.Context) error { return s.call(ctx, "stop", nil, nil) }

// Position is where the stream is now.
func (s *Stream) Position() (StreamPosition, error) {
	var at struct {
		ID       *string `json:"id"`
		Lifetime *string `json:"lifetime"`
		After    int64   `json:"after"`
		Ack      int64   `json:"ack"`
		Input    int64   `json:"input"`
	}
	if err := s.direct("position", nil, &at); err != nil {
		return StreamPosition{}, err
	}
	p := StreamPosition{After: at.After, Input: at.Input}
	if at.ID != nil {
		p.ID = *at.ID
	}
	if at.Lifetime != nil {
		p.Lifetime = *at.Lifetime
	}
	return p, nil
}

func (s *Stream) direct(op string, in, out any) error {
	err := s.object.Call(op, in, out)
	if codeName(err) == "not_found" {
		return engine.ErrClosed
	}
	return engineError(err)
}

// Close has the guest forget the stream, stopping its work, and releases it here.
func (s *Stream) Close(ctx context.Context) error {
	err := s.call(ctx, "close", nil, nil)
	s.Detach()
	return err
}

// Detach releases the stream here and leaves it in the guest, to be read on with
// ResumeStream. A Read that waits ends with engine.ErrClosed.
func (s *Stream) Detach() {
	s.mu.Lock()
	closed := s.closed
	s.closed = true
	s.mu.Unlock()
	if !closed {
		_ = s.object.Close()
	}
	<-s.done
}
