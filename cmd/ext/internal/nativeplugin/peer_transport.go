package nativeplugin

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/plugin/peer"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
)

func peerHandler(ctx context.Context, directory *peer.Directory, peers map[plugin.Identity]Peer, invoke bool) library.Handler {
	return func(data json.RawMessage) (any, error) {
		var event struct {
			Identity plugin.Identity `json:"identity"`
			Request  json.RawMessage `json:"request"`
		}
		if err := plugin.Decode(data, &event); err != nil {
			return nil, err
		}
		selected, ok := peers[event.Identity]
		if !ok {
			return nil, plugin.ErrNotFound
		}
		backend, err := directory.Backend(selected.Advertisement)
		if err != nil {
			return nil, err
		}
		defer backend.Close()
		if !invoke {
			return backend.Handshake(ctx)
		}
		var request plugin.Request
		if err := plugin.Decode(event.Request, &request); err != nil {
			return nil, err
		}
		return backend.Invoke(ctx, request)
	}
}

// ServePeer advertises a contract on an already reviewed graph and removes its
// registration on graceful shutdown. The lease bounds crash recovery.
func (g *Graph) ServePeer(ctx context.Context, descriptor plugin.Descriptor, contract plugin.ContractRef, checkReview, ready func() error) error {
	if !peer.Supported() {
		return plugin.ErrUnsupported
	}
	if g.publication == nil || checkReview == nil {
		return fmt.Errorf("peer service requires a published, reviewed graph")
	}
	var sessions []struct {
		Identity plugin.Identity
		Contract plugin.ContractRef
		Session  string
	}
	if err := g.Root.Call("observe", nil, &sessions); err != nil {
		return err
	}
	var session string
	for _, node := range sessions {
		if node.Identity == descriptor.Identity && node.Contract == contract {
			session = node.Session
			break
		}
	}
	if session == "" {
		return plugin.ErrNotFound
	}
	advertised := descriptor.Clone()
	advertised.Contracts = nil
	advertised.Reverse = nil
	for _, c := range descriptor.Contracts {
		if c.ContractRef == contract {
			advertised.Contracts = []plugin.Contract{c}
			break
		}
	}
	directory, err := peerDirectory(g.publication.path)
	if err != nil {
		return err
	}
	published, err := directory.Publish(ctx, advertised, peer.PublishOptions{
		Namespace:   g.publication.namespace,
		SessionID:   session,
		CheckReview: func(context.Context) error { return checkReview() },
		Authorize: func(context.Context, plugin.Request) error {
			// CheckReview is the installed package's approval; the transport
			// has already constrained calls to the reviewed descriptor.
			return nil
		},
		Invoke: func(ctx context.Context, request plugin.Request) (plugin.Response, error) {
			var response plugin.Response
			deadline, _ := ctx.Deadline()
			err := g.Root.Call("call", map[string]any{
				"call":       map[string]any{"contract": request.Contract, "operation": request.Operation, "payload": request.Payload},
				"timeout_ms": max(time.Until(deadline).Milliseconds(), 1),
			}, &response)
			return response, err
		},
		BeforeRenew: func(context.Context) error { return g.Root.Call("observe", nil, nil) },
	})
	if err != nil {
		return err
	}
	if err := ready(); err != nil {
		return errors.Join(err, published.Close())
	}
	return published.Wait()
}
