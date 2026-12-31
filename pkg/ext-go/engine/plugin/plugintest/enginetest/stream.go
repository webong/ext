package enginetest

import (
	"context"
	"encoding/json"
	"errors"
	"os"

	"github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/author"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/eventstream"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
)

// StreamGuest is GuestEnv's value for a guest with event streams (NewStreamGuest).
const StreamGuest = "streams"

// NewStreamGuest is a guest whose streams write the numbers from 1 to the
// parameters' count, then echo their input until they are stopped, and then
// write "bye". With exit, they end the process in place of the echo.
func NewStreamGuest() (*plugin.Guest, plugin.Descriptor, func() error, error) {
	service, err := eventstream.New(eventstream.Options{Capacity: 4, MaxItems: 50, Scope: eventstream.OneHost, Lifetime: "process",
		Open: func(_ context.Context, _ plugin.Request, parameters json.RawMessage) (eventstream.Work, error) {
			var in struct {
				Count int  `json:"count"`
				Exit  bool `json:"exit"`
			}
			if err := plugin.Decode(parameters, &in); err != nil {
				return nil, &plugin.RemoteError{Code: "invalid", Message: "count is a number"}
			}
			return func(ctx context.Context, s *eventstream.Stream) error {
				for i := 1; i <= in.Count; i++ {
					if err := s.Write(i); err != nil {
						return err
					}
				}
				if in.Exit {
					os.Exit(1)
				}
				for {
					value, err := s.Input(ctx)
					if errors.Is(err, context.Canceled) {
						return s.Write("bye")
					}
					if err != nil {
						return err
					}
					if err := s.Write(value); err != nil {
						return err
					}
				}
			}, nil
		}})
	if err != nil {
		return nil, plugin.Descriptor{}, nil, err
	}
	r, err := author.New(plugin.Identity{ID: "cgoengine/streams", Revision: "r1"})
	if err == nil {
		err = service.Register(r)
	}
	if err != nil {
		return nil, plugin.Descriptor{}, nil, err
	}
	guest, err := r.Guest(author.Options{Authorize: func(context.Context, plugin.Request) error { return nil }})
	return guest, r.Descriptor(), service.Close, err
}

func runStreamGuest() int {
	guest, _, stop, err := NewStreamGuest()
	if err != nil {
		return 2
	}
	err = jsonline.ServeStdio(context.Background(), guest)
	_ = stop()
	if err != nil {
		return 1
	}
	return 0
}
