package peer

import (
	"context"
	"encoding/json"
	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/engine/plugin"
	"time"
)

type PublishOptions struct {
	// Namespace identifies the host in ledger references. It does not grant access.
	Namespace string
	// SessionID can bind a publication to an existing unique execution graph
	// session. Leave it empty for a randomly generated ID. Never reuse an ID.
	SessionID string
	// CheckReview optionally rechecks publication-wide approval for each
	// handshake and call. Authorize is required for every operation.
	CheckReview func(context.Context) error
	Authorize   func(context.Context, plugin.Request) error
	// Invoke handles an authorized request. The transport supplies the response
	// correlation ID and protocol version. Return a payload or a structured
	// RemoteError in the response for expected application outcomes.
	Invoke func(context.Context, plugin.Request) (plugin.Response, error)
	// BeforeRenew can reject renewal when a separately owned execution graph
	// can no longer serve. Callbacks can run concurrently and should honor ctx.
	BeforeRenew func(context.Context) error
}

// Publication owns one socket and its ledger lease.
type Publication struct {
	session ledger.VertexRef
	cancel  context.CancelFunc
	done    chan struct{}
	err     error // published before done closes
}

func (p *Publication) Session() ledger.VertexRef { return p.session }
func (p *Publication) Done() <-chan struct{}     { return p.done }

// Wait returns once the socket has been shut down and its lease withdrawn.
func (p *Publication) Wait() error { <-p.done; return p.err }

// Close disables new calls, withdraws the registration, and drains in-flight
// requests within the transport deadline. It does not stop the application.
func (p *Publication) Close() error {
	p.cancel()
	return p.Wait()
}

// Publish delegates transport and lease lifetime to the canonical C engine.
func (d *Directory) Publish(ctx context.Context, descriptor plugin.Descriptor, opts PublishOptions) (*Publication, error) {
	if opts.Authorize == nil || opts.Invoke == nil {
		return nil, plugin.ErrDenied
	}
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	life, cancel := context.WithCancel(ctx)
	policy := func(fn func(context.Context) error) library.Handler {
		return func(json.RawMessage) (any, error) {
			if err := life.Err(); err != nil {
				return nil, err
			}
			if fn != nil {
				return nil, fn(life)
			}
			return nil, nil
		}
	}
	handlers := library.Handlers{
		"peer_review": policy(opts.CheckReview), "peer_renew": policy(opts.BeforeRenew),
		"peer_invoke": func(data json.RawMessage) (any, error) {
			var in struct {
				Request  plugin.Request `json:"request"`
				Deadline int64          `json:"deadline_ms"`
				Timeout  int64          `json:"timeout_ms"`
			}
			if err := json.Unmarshal(data, &in); err != nil {
				return nil, err
			}
			call, done := context.WithDeadline(life, time.UnixMilli(in.Deadline))
			defer done()
			if err := call.Err(); err != nil {
				return nil, err
			}
			if err := opts.Authorize(call, in.Request); err != nil {
				return plugin.Response{APIVersion: plugin.APIVersion, ID: in.Request.ID, Error: &plugin.RemoteError{Code: "denied", Message: "provider denied the operation"}}, nil
			}
			if err := call.Err(); err != nil {
				return nil, err
			}
			response, err := opts.Invoke(call, in.Request)
			response.APIVersion = plugin.APIVersion
			response.ID = in.Request.ID
			return response, err
		},
	}
	config := map[string]any{"mode": "server", "namespace": opts.Namespace, "descriptor": descriptor}
	if opts.SessionID != "" {
		config["session_id"] = opts.SessionID
	}
	obj, err := d.object(config, handlers)
	if err != nil {
		cancel()
		return nil, err
	}
	if err = obj.Call("start", nil, nil); err != nil {
		cancel()
		obj.Close()
		return nil, nativeError(err)
	}
	ready, err := await(life, obj, true)
	if err != nil {
		cancel()
		obj.Close()
		return nil, err
	}
	p := &Publication{session: ready.Advertisement.Session, cancel: cancel, done: make(chan struct{})}
	go func() {
		defer close(p.done)
		defer cancel()
		defer obj.Close()
		_, p.err = await(life, obj, false)
		if life.Err() != nil {
			_ = obj.Call("stop", nil, nil)
			drain, done := context.WithTimeout(context.Background(), callLimit+callMargin)
			defer done()
			_, p.err = await(drain, obj, false)
		}
	}()
	return p, nil
}
