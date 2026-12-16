package refhost

import (
	"context"
	"errors"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"sync"
	"time"
)

func eventCode(err error) string {
	if err == nil {
		return "ok"
	}
	var remote *plugin.RemoteError
	if errors.As(err, &remote) && remote != nil && plugin.ValidIdentifier(remote.Code) {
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
	case errors.Is(err, plugin.ErrDraining):
		return "draining"
	default:
		return "failed"
	}
}

func observe(ctx context.Context, observer plugin.Observer, event plugin.Event, start time.Time, err error) {
	if observer != nil {
		if !plugin.ValidIdentifier(event.Operation) {
			event.Operation = ""
		}
		if event.Contract.Validate() != nil {
			event.Contract = plugin.ContractRef{}
		}
		event.Duration, event.Code = time.Since(start), eventCode(err)
		observer(ctx, event)
	}
}

// callbackSink applies the host-side limits as a backstop and calls fn. It is
// the sink a Session installs for CallProgress.
type callbackSink struct {
	limiter *plugin.Limiter
	fn      func(plugin.Progress)
	mu      sync.Mutex
}

func newCallbackSink(l plugin.ProgressLimits, fn func(plugin.Progress)) *callbackSink {
	return &callbackSink{limiter: plugin.NewLimiter(l, nil), fn: fn}
}

func (s *callbackSink) Deliver(p plugin.Progress) (bool, error) {
	if err := p.Validate(); err != nil {
		return false, err
	}
	// A guest reports its own drops; the count it sends is added to ours.
	sent := p.Dropped
	if p.Kind == "log" && p.Text == "" && p.Stream == "" && sent > 0 {
		// A marker carries only a count. It is folded into the total reported by
		// the next event or the final marker, and is not itself rate-limited.
		s.limiter.Carry(sent)
		return true, nil
	}
	dropped, ok := s.limiter.Admit(p)
	if !ok {
		s.limiter.Carry(sent) // the dropped event's own count must not vanish with it
		return false, nil
	}
	p.Dropped = sent + dropped
	s.call(p)
	return true, nil
}

// finish delivers a final marker for events never reported.
func (s *callbackSink) finish() {
	if n := s.limiter.Pending(); n > 0 {
		s.call(plugin.Progress{Kind: "log", Dropped: n})
	}
}

func (s *callbackSink) call(p plugin.Progress) {
	if s.fn == nil {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.fn(p)
}

// validateReverse checks the reverse options a session is opened with.
func validateReverse(o plugin.ReverseOptions) error {
	if o.Handle == nil || o.Authorize == nil {
		return plugin.ErrDenied
	}
	if o.Timeout < 0 || o.MaxPayloadBytes < 0 || o.MaxPayloadBytes > plugin.MaxFrameBytes || o.MaxInFlight < 0 || o.MaxInFlight > 1024 {
		return plugin.ErrInvalid
	}
	return nil
}

// publicError returns err's RemoteError when it is one a peer will accept, and
// the generic failure otherwise. A handler's own RemoteError is copied into a
// frame, and a frame whose error has an invalid code or an over-long message is
// a protocol violation for the receiver, which would end its connection: one
// handler bug must not take the connection down.
func publicError(remote *plugin.RemoteError, generic string) *plugin.RemoteError {
	copied := *remote
	if (plugin.Response{APIVersion: plugin.APIVersion, ID: "x", Error: &copied}).Validate("x") != nil {
		return &plugin.RemoteError{Code: "operation_failed", Message: generic}
	}
	return &copied
}
