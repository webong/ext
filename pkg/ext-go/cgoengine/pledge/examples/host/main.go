//go:build cgo && ext_pledge_cgo

// Command host is the Go entry of the cross-language host check (scripts/pledge-cengine.sh): it starts
// the guest through the C engine, sends each request file and prints one response per line, as the
// Rust, Zig and Node.js hosts do. It reaches the engine through cengine/pledge, the one Go API, and
// chooses the cgo driver by importing it (cgoengine/pledge/linked, built with ext_pledge_cgo).
package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	_ "github.com/webong/ext/pkg/ext-go/cgoengine/pledge/linked"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
)

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func run() error {
	args := os.Args
	if len(args) < 4 {
		return fmt.Errorf("usage: host GUEST DESCRIPTOR REQUEST...")
	}
	b, err := os.ReadFile(args[2])
	if err != nil {
		return err
	}
	var d plugin.Descriptor
	if err = json.Unmarshal(b, &d); err != nil {
		return err
	}
	guest, err := filepath.Abs(args[1])
	if err != nil {
		return err
	}
	lib, err := pledge.Default()
	if err != nil {
		return err
	}
	ctx := context.Background()
	allow := func(context.Context, plugin.Request) error { return nil }
	session, err := lib.OpenProcess(ctx, d, pledge.Launch{Executable: guest}, plugin.Options{
		Verify:    func(_ context.Context, actual plugin.Descriptor) error { return plugin.MatchHandshake(d, actual) },
		Authorize: allow,
	})
	if err != nil {
		return err
	}
	defer session.Close(ctx)
	for _, file := range args[3:] {
		if b, err = os.ReadFile(file); err != nil {
			return err
		}
		var request plugin.Request
		if err = json.Unmarshal(b, &request); err != nil {
			return err
		}
		response := plugin.Response{APIVersion: plugin.APIVersion, ID: request.ID}
		payload, err := session.Call(ctx, request.Contract, request.Operation, request.Payload)
		var remote *plugin.RemoteError
		switch {
		case err == nil:
			response.Payload = payload
		case errors.As(err, &remote):
			response.Error = remote
		default:
			return err
		}
		out, err := json.Marshal(response)
		if err != nil {
			return err
		}
		fmt.Println(string(out))
	}
	return nil
}
