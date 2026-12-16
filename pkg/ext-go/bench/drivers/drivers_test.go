//go:build cgo && ext_cengine && ext_pledge_cgo

// Package drivers compares the ways a Go program reaches lib/pledge: the direct cgo binding
// (cgoengine/pledge, built with ext_cengine), and the one binding cengine/pledge over two drivers
// of the engine's library interface, cgo (cgoengine/pledge/linked) and purego (EXT_PLEDGE_LIBRARY).
// Each benchmark runs the same work on each; the guest is in-process, so what differs is the
// binding and its driver, not process I/O.
//
//	CGO_CFLAGS="-I lib/pledge/include -DEXT_PLEDGE_HOST_STATIC" CGO_LDFLAGS="-L<build> -lpthread -lm" \
//	EXT_PLEDGE_LIBRARY=<build>/libext_pledge_host.dylib \
//	go test -tags 'ext_cengine ext_pledge_cgo' -run '^$' -bench . ./pkg/ext-go/bench/drivers
package drivers

import (
	"context"
	"encoding/json"
	"os"
	"strconv"
	"strings"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	direct "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/linked"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/inprocess"
)

var ref = plugin.ContractRef{Name: "bench.echo", Version: "v1"}

func descriptor() plugin.Descriptor {
	return plugin.Descriptor{APIVersion: plugin.APIVersion, Identity: plugin.Identity{ID: "bench", Revision: "1"},
		Contracts: []plugin.Contract{{ContractRef: ref, Operations: []plugin.Operation{{Name: "echo"}}}}}
}

func options() plugin.Options {
	d := descriptor()
	return plugin.Options{
		Verify:    func(context.Context, plugin.Descriptor) error { return nil },
		Authorize: func(context.Context, plugin.Request) error { return nil },
		Connect: func(context.Context, plugin.Descriptor) (plugin.Backend, error) {
			g, err := plugin.NewGuest(d, plugin.GuestOptions{Handler: func(_ context.Context, r plugin.Request) (json.RawMessage, error) { return r.Payload, nil }})
			if err != nil {
				return nil, err
			}
			return inprocess.New(g)
		},
	}
}

type session interface {
	Call(context.Context, plugin.ContractRef, string, json.RawMessage) (json.RawMessage, error)
	Abort() error
}

type engine struct {
	name    string
	open    func() (session, error)
	service func(string, json.RawMessage) (json.RawMessage, error)
}

func engines(b *testing.B) []engine {
	b.Helper()
	ctx := context.Background()
	out := []engine{{
		name:    "direct-cgo",
		open:    func() (session, error) { return direct.Open(ctx, descriptor(), options()) },
		service: direct.EngineCall,
	}}
	bound := func(name string, lib *pledge.Library) engine {
		return engine{name: name, open: func() (session, error) { return lib.Open(ctx, descriptor(), options()) }, service: lib.EngineCall}
	}
	cgo, err := linked.Bind()
	if err != nil {
		b.Fatal(err)
	}
	out = append(out, bound("interface-cgo", cgo))
	if path := os.Getenv("EXT_PLEDGE_LIBRARY"); path != "" {
		native, err := library.Open(path)
		if err != nil {
			b.Fatal(err)
		}
		lib, err := pledge.Bind(native)
		if err != nil {
			b.Fatal(err)
		}
		out = append(out, bound("interface-purego", lib))
	}
	return out
}

// BenchmarkCall is one call through an open session, by payload size.
func BenchmarkCall(b *testing.B) {
	for _, size := range []int{16, 4 << 10, 256 << 10} {
		payload, _ := json.Marshal(map[string]string{"s": strings.Repeat("x", size)})
		for _, e := range engines(b) {
			b.Run(e.name+"/"+byteSize(size), func(b *testing.B) {
				s, err := e.open()
				if err != nil {
					b.Fatal(err)
				}
				defer s.Abort()
				b.SetBytes(int64(len(payload)))
				b.ResetTimer()
				for b.Loop() {
					if _, err := s.Call(context.Background(), ref, "echo", payload); err != nil {
						b.Fatal(err)
					}
				}
			})
		}
	}
}

// BenchmarkOpen is admitting a session (verify, connect, handshake) and aborting it.
func BenchmarkOpen(b *testing.B) {
	for _, e := range engines(b) {
		b.Run(e.name, func(b *testing.B) {
			for b.Loop() {
				s, err := e.open()
				if err != nil {
					b.Fatal(err)
				}
				_ = s.Abort()
			}
		})
	}
}

// BenchmarkService is one pure service: validating a descriptor.
func BenchmarkService(b *testing.B) {
	input, _ := json.Marshal(descriptor())
	for _, e := range engines(b) {
		b.Run(e.name, func(b *testing.B) {
			for b.Loop() {
				if _, err := e.service("descriptor.validate", input); err != nil {
					b.Fatal(err)
				}
			}
		})
	}
}

func byteSize(n int) string {
	if n >= 1<<10 {
		return strconv.Itoa(n>>10) + "KiB"
	}
	return strconv.Itoa(n) + "B"
}
