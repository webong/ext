//go:build darwin || linux

package peer

import (
	"context"
	"encoding/json"
	"errors"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"sync/atomic"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	native "github.com/webong/ext/pkg/ext-go/cengine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin"
)

func testLibraries(t *testing.T) (*ledger.Library, *native.Library) {
	t.Helper()
	ledgerPath, pluginPath := os.Getenv("EXT_LEDGER_LIBRARY"), os.Getenv("EXT_PLUGIN_LIBRARY")
	if ledgerPath == "" || pluginPath == "" {
		t.Skip("set EXT_LEDGER_LIBRARY and EXT_PLUGIN_LIBRARY to the built shared libraries")
	}
	n, err := library.Open(ledgerPath)
	if err != nil {
		t.Fatal(err)
	}
	lib, err := ledger.Bind(n)
	if err != nil {
		t.Fatal(err)
	}
	engine, err := native.Default()
	if err != nil {
		t.Fatal(err)
	}
	return lib, engine
}

func testDescriptor(id string) plugin.Descriptor {
	return plugin.Descriptor{
		APIVersion: plugin.APIVersion,
		Identity:   plugin.Identity{ID: id, Revision: "test-v1", Version: "1.0.0"},
		Contracts: []plugin.Contract{{
			ContractRef: plugin.ContractRef{Name: "example.value", Version: "v1"},
			Operations:  []plugin.Operation{{Name: "read"}, {Name: "write", Surface: "local"}},
		}},
	}
}

func echo(_ context.Context, req plugin.Request) (plugin.Response, error) {
	return plugin.Response{Payload: req.Payload}, nil
}

func allowRequest(context.Context, plugin.Request) error { return nil }

func reviewDescriptor(d plugin.Descriptor) Verify {
	return func(_ context.Context, ad Advertisement) error {
		if ad.BindingDigest() == "" {
			return plugin.ErrDenied
		}
		return plugin.MatchHandshake(d, ad.Descriptor)
	}
}

func TestPeerPublishConnectAndDetach(t *testing.T) {
	lib, engine := testLibraries(t)
	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
	defer cancel()
	path := filepath.Join(t.TempDir(), "ledger")
	owner, err := NewDirectory(lib, path)
	if err != nil {
		t.Fatal(err)
	}
	consumer, err := NewDirectory(lib, path)
	if err != nil {
		t.Fatal(err)
	}
	var calls atomic.Int64
	primary := testDescriptor("example/primary")
	options := PublishOptions{
		Namespace: "example.primary",
		Authorize: func(_ context.Context, req plugin.Request) error {
			if string(req.Payload) != `"approved"` {
				return plugin.ErrDenied
			}
			return nil
		},
		Invoke: func(ctx context.Context, req plugin.Request) (plugin.Response, error) {
			calls.Add(1)
			return echo(ctx, req)
		},
	}
	pub, err := owner.Publish(ctx, primary, options)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = pub.Close() })
	ref := primary.Contracts[0].ContractRef
	want := Selection{Identity: primary.Identity, Contract: ref, Operation: "read"}
	ad, err := consumer.Discover(ctx, want, reviewDescriptor(primary))
	if err != nil || ad.Session != pub.Session() {
		t.Fatalf("discovery failed: %+v %v", ad, err)
	}
	_, err = consumer.Discover(ctx, want, func(context.Context, Advertisement) error { return plugin.ErrDenied })
	if !errors.Is(err, plugin.ErrDenied) {
		t.Fatalf("unreviewed peer: %v", err)
	}
	for _, other := range []Selection{
		{Identity: plugin.Identity{ID: primary.Identity.ID, Revision: "different", Version: primary.Identity.Version}, Contract: ref},
		{Identity: primary.Identity, Contract: plugin.ContractRef{Name: ref.Name, Version: "v2"}},
		{Identity: primary.Identity, Contract: ref, Operation: "delete"},
	} {
		if _, err := consumer.Discover(ctx, other, reviewDescriptor(primary)); !errors.Is(err, plugin.ErrNotFound) {
			t.Fatalf("wrong selection was not rejected: %+v %v", other, err)
		}
	}
	duplicate, err := owner.Publish(ctx, primary, options)
	if err != nil {
		t.Fatal(err)
	}
	defer duplicate.Close()
	if _, err := consumer.Discover(ctx, want, reviewDescriptor(primary)); !errors.Is(err, plugin.ErrAmbiguous) {
		t.Fatalf("ambiguous peer: %v", err)
	}
	want.Session = pub.Session()
	connect := ConnectOptions{
		Verify: reviewDescriptor(primary),
		Authorize: func(_ context.Context, req plugin.Request) error {
			if string(req.Payload) == `"blocked-by-client"` {
				return plugin.ErrDenied
			}
			return nil
		},
	}
	session, err := consumer.Connect(ctx, engine, want, connect)
	if err != nil {
		t.Fatal(err)
	}
	defer session.Abort()
	if _, err := session.Call(ctx, ref, "write", json.RawMessage(`"approved"`)); !errors.Is(err, plugin.ErrDenied) {
		t.Fatalf("operation restriction: %v", err)
	}
	if _, err := session.Call(ctx, ref, "read", json.RawMessage(`"blocked-by-client"`)); !errors.Is(err, plugin.ErrDenied) {
		t.Fatalf("consumer approval: %v", err)
	}
	var remote *plugin.RemoteError
	if _, err := session.Call(ctx, ref, "read", json.RawMessage(`"unapproved"`)); !errors.As(err, &remote) || remote.Code != "denied" {
		t.Fatalf("publisher approval: %v", err)
	}
	if n := calls.Load(); n != 0 {
		t.Fatalf("denied calls ran the operation: %d", n)
	}
	if out, err := session.Call(ctx, ref, "read", json.RawMessage(`"approved"`)); err != nil || string(out) != `"approved"` {
		t.Fatalf("approved call: %s %v", out, err)
	}

	secondary := testDescriptor("example/secondary")
	reverse, err := consumer.Publish(ctx, secondary, PublishOptions{Namespace: "example.consumer", Authorize: allowRequest, Invoke: echo})
	if err != nil {
		t.Fatal(err)
	}
	defer reverse.Close()
	other, err := owner.Connect(ctx, engine, Selection{Identity: secondary.Identity, Contract: ref}, ConnectOptions{Verify: reviewDescriptor(secondary), Authorize: allowRequest})
	if err != nil {
		t.Fatal(err)
	}
	defer other.Abort()
	if out, err := other.Call(ctx, ref, "read", json.RawMessage(`"reciprocal"`)); err != nil || string(out) != `"reciprocal"` {
		t.Fatalf("reciprocal call: %s %v", out, err)
	}
	if err := other.Close(ctx); err != nil {
		t.Fatal(err)
	}
	if _, err := other.Call(ctx, ref, "read", json.RawMessage(`null`)); !errors.Is(err, plugin.ErrClosed) {
		t.Fatalf("detached consumer: %v", err)
	}
	if _, err := owner.Discover(ctx, Selection{Identity: secondary.Identity, Contract: ref}, reviewDescriptor(secondary)); err != nil {
		t.Fatalf("detach affected independently owned publisher: %v", err)
	}
	if err := pub.Close(); err != nil {
		t.Fatal(err)
	}
	if _, err := consumer.Discover(ctx, want, reviewDescriptor(primary)); !errors.Is(err, plugin.ErrNotFound) {
		t.Fatalf("withdrawn registration: %v", err)
	}
	if _, err := session.Call(ctx, ref, "read", json.RawMessage(`"approved"`)); err == nil || calls.Load() != 1 {
		t.Fatalf("old session used a replacement registration: %v", err)
	}
}

func TestPeerHandshakeAndExpiredLease(t *testing.T) {
	lib, engine := testLibraries(t)
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	dir, err := NewDirectory(lib, filepath.Join(t.TempDir(), "ledger"))
	if err != nil {
		t.Fatal(err)
	}
	db, err := dir.open(ctx)
	if err != nil {
		t.Fatal(err)
	}
	defer db.Close()
	socketDir, err := os.MkdirTemp("", "ext-p-test-")
	if err != nil {
		t.Fatal(err)
	}
	defer os.RemoveAll(socketDir)
	d := testDescriptor("example/handshake")
	ad := Advertisement{Session: ledger.VertexRef{Namespace: "example.host", ID: "wrong-descriptor"}, Socket: filepath.Join(socketDir, "sock"), Descriptor: d}
	var mismatch atomic.Bool
	mismatch.Store(true)
	var invocations atomic.Int64
	server := &http.Server{Handler: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/descriptor" {
			actual := d.Clone()
			if mismatch.Load() {
				actual.Contracts[0].Operations[0].Surface = "wrong"
			}
			json.NewEncoder(w).Encode(actual)
			return
		}
		invocations.Add(1)
		t.Error("expired lease reached the peer endpoint")
		http.NotFound(w, r)
	})}
	listener, err := net.Listen("unix", ad.Socket)
	if err != nil {
		t.Fatal(err)
	}
	defer server.Close()
	go server.Serve(listener)
	if err := db.PublishPeer(ctx, ad.Session.ID, ad, time.Second); err != nil {
		t.Fatal(err)
	}
	want := Selection{Identity: d.Identity, Contract: d.Contracts[0].ContractRef}
	if _, err := dir.Discover(ctx, want, reviewDescriptor(d)); !errors.Is(err, plugin.ErrMismatch) {
		t.Fatalf("descriptor mismatch: %v", err)
	}
	if session, err := dir.Connect(ctx, engine, want, ConnectOptions{Verify: reviewDescriptor(d), Authorize: allowRequest}); err == nil {
		session.Abort()
		t.Fatal("connected with a mismatched descriptor")
	}
	mismatch.Store(false)
	session, err := dir.Connect(ctx, engine, want, ConnectOptions{Verify: reviewDescriptor(d), Authorize: allowRequest})
	if err != nil {
		t.Fatal(err)
	}
	defer session.Abort()
	for {
		ads, err := dir.Advertisements(ctx)
		if err != nil {
			t.Fatal(err)
		}
		if len(ads) == 0 {
			break
		}
		time.Sleep(10 * time.Millisecond)
	}
	if _, err := session.Call(ctx, want.Contract, "read", json.RawMessage(`null`)); err == nil || invocations.Load() != 0 {
		t.Fatalf("expired session was callable: %v", err)
	}
}
