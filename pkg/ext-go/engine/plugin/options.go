package plugin

import (
	"context"
	"time"
)

// Options is what a host session is opened with: the policy callbacks, the
// transport and the bounds. The C engine's sessions (cengine/pledge) take it.
type Options struct {
	// Verify must check the reviewed package selection before Connect may run.
	// A digest proves content equality, not publisher trust or permission.
	Verify  func(context.Context, Descriptor) error
	Connect func(context.Context, Descriptor) (Backend, error)
	// Authorize is required, called on every invocation, and receives copies.
	Authorize func(context.Context, Request) error
	// Timeout bounds handshake and calls without an earlier caller deadline.
	Timeout time.Duration
	// Observer receives metadata for admission and completed calls.
	Observer Observer
	// Requirements are checked before verification or connection.
	Requirements []Requirement
	// Reverse, when set, offers services to the plugin: calls from the plugin to
	// the host, limited to what its descriptor declares in Reverse. Without it
	// every reverse call is denied.
	Reverse *ReverseOptions
}

type State string

const (
	StateReady    State = "ready"
	StateDraining State = "draining"
	StateClosed   State = "closed"
	StateFailed   State = "failed"
)
