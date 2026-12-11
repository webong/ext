// The Go reference driver for the language-neutral peer cases. It exposes only
// test commands and never chooses a provider outside the specified ledger.
package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"slices"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	native "github.com/webong/ext/pkg/ext-go/cengine/plugin"
	"github.com/webong/ext/pkg/ext-go/cengine/plugin/peer"
	"github.com/webong/ext/pkg/ext-go/engine/plugin"
)

type command struct {
	Action            string
	Name              string
	Session           ledger.VertexRef
	Identity          *plugin.Identity
	Contract          *plugin.ContractRef
	Operation         string
	AllowedOperations []string
	Review            string
	Payload           json.RawMessage
}

type driver struct {
	ctx          context.Context
	descriptor   plugin.Descriptor
	directory    *peer.Directory
	engine       *native.Library
	publications map[string]*peer.Publication
	sessions     map[string]*native.Session
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func run() error {
	if len(os.Args) != 2 {
		return errors.New("usage: peer-driver absolute-ledger-path")
	}
	var descriptor plugin.Descriptor
	if err := plugin.Decode([]byte(os.Getenv("EXT_PEER_CASE_DESCRIPTOR")), &descriptor); err != nil {
		return err
	}
	if err := descriptor.Validate(); err != nil || len(descriptor.Contracts) != 1 {
		return errors.New("fixture must declare one valid contract")
	}
	image, err := library.Open(os.Getenv("EXT_LEDGER_LIBRARY"))
	if err != nil {
		return err
	}
	lib, err := ledger.Bind(image)
	if err != nil {
		return err
	}
	directory, err := peer.NewDirectory(lib, os.Args[1])
	if err != nil {
		return err
	}
	engine, err := native.Default()
	if err != nil {
		return err
	}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	state := driver{
		ctx: ctx, descriptor: descriptor, directory: directory, engine: engine,
		publications: make(map[string]*peer.Publication), sessions: make(map[string]*native.Session),
	}
	defer state.close()
	input := bufio.NewScanner(os.Stdin)
	input.Buffer(make([]byte, 4096), 1<<20)
	output := json.NewEncoder(os.Stdout)
	for input.Scan() {
		var cmd command
		if err := plugin.Decode(input.Bytes(), &cmd); err != nil {
			return err
		}
		result, err := state.execute(cmd)
		reply := map[string]any{"status": status(err)}
		if err == nil {
			reply["result"] = result
		} else {
			reply["diagnostic"] = err.Error()
		}
		if err := output.Encode(reply); err != nil {
			return err
		}
	}
	return input.Err()
}

func (d *driver) close() {
	for _, session := range d.sessions {
		_ = session.Abort()
	}
	for _, publication := range d.publications {
		_ = publication.Close()
	}
}

func (d *driver) execute(cmd command) (any, error) {
	ctx, cancel := context.WithTimeout(d.ctx, 7*time.Second)
	defer cancel()
	want := peer.Selection{Identity: d.descriptor.Identity, Contract: d.descriptor.Contracts[0].ContractRef, Session: cmd.Session}
	if cmd.Identity != nil {
		want.Identity = *cmd.Identity
	}
	if cmd.Contract != nil {
		want.Contract = *cmd.Contract
	}
	switch cmd.Action {
	case "publish":
		if _, exists := d.publications[cmd.Name]; exists {
			return nil, plugin.ErrInvalid
		}
		publication, err := d.directory.Publish(d.ctx, d.descriptor, peer.PublishOptions{
			Namespace: "fixture",
			CheckReview: func(context.Context) error {
				if cmd.Review == "deny" {
					return plugin.ErrDenied
				}
				return nil
			},
			Authorize: func(_ context.Context, req plugin.Request) error {
				if req.Operation == "blocked" {
					return plugin.ErrDenied
				}
				return nil
			},
			Invoke: func(_ context.Context, req plugin.Request) (plugin.Response, error) {
				return plugin.Response{Payload: req.Payload}, nil
			},
		})
		if err != nil {
			return nil, err
		}
		d.publications[cmd.Name] = publication
		return map[string]ledger.VertexRef{"session": publication.Session()}, nil
	case "withdraw":
		publication, ok := d.publications[cmd.Name]
		if !ok {
			return nil, plugin.ErrNotFound
		}
		delete(d.publications, cmd.Name)
		return nil, publication.Close()
	case "discover":
		want.Operation = cmd.Operation
		found, err := d.directory.Discover(ctx, want, d.verify(cmd.Review))
		if err != nil {
			return nil, err
		}
		return found.Descriptor, nil
	case "connect":
		if _, exists := d.sessions[cmd.Name]; exists {
			return nil, plugin.ErrInvalid
		}
		session, err := d.directory.Connect(ctx, d.engine, want, peer.ConnectOptions{
			Verify: d.verify(cmd.Review),
			Authorize: func(_ context.Context, req plugin.Request) error {
				if slices.Contains(cmd.AllowedOperations, req.Operation) {
					return nil
				}
				return plugin.ErrDenied
			},
		})
		if err == nil {
			d.sessions[cmd.Name] = session
		}
		return nil, err
	case "call":
		session := d.sessions[cmd.Name]
		if session == nil {
			return nil, plugin.ErrNotFound
		}
		return session.Call(ctx, want.Contract, cmd.Operation, cmd.Payload)
	case "detach":
		session := d.sessions[cmd.Name]
		if session == nil {
			return nil, plugin.ErrNotFound
		}
		return nil, session.Close(ctx)
	default:
		return nil, plugin.ErrInvalid
	}
}

func (d *driver) verify(review string) peer.Verify {
	return func(_ context.Context, candidate peer.Advertisement) error {
		if review == "deny" || candidate.BindingDigest() == "" {
			return plugin.ErrDenied
		}
		expected := d.descriptor
		if review == "mismatched" {
			expected = expected.Clone()
			expected.Contracts[0].Operations[0].Surface = "wrong"
		}
		return plugin.MatchHandshake(expected, candidate.Descriptor)
	}
}

func status(err error) string {
	if err == nil {
		return "ok"
	}
	var remote *plugin.RemoteError
	if errors.As(err, &remote) {
		return remote.Code
	}
	for _, item := range []struct {
		error error
		name  string
	}{
		{plugin.ErrMismatch, "mismatch"},
		{plugin.ErrDenied, "denied"},
		{plugin.ErrNotFound, "not_found"},
		{plugin.ErrAmbiguous, "ambiguous"},
		{plugin.ErrClosed, "closed"},
		{plugin.ErrInvalid, "invalid"},
		{context.DeadlineExceeded, "timeout"},
	} {
		if errors.Is(err, item.error) {
			return item.name
		}
	}
	return "failed"
}
