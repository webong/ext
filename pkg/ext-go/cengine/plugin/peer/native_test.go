//go:build darwin || linux

package peer

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/engine/plugin"
)

func TestPeerNativeLifecycle(t *testing.T) {
	lib, engine := testLibraries(t)
	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
	defer cancel()
	directory, err := NewDirectory(lib, filepath.Join(t.TempDir(), "ledger"))
	if err != nil {
		t.Fatal(err)
	}
	descriptor := testDescriptor("example/lifecycle")
	entered := make(chan struct{}, 1)
	var revoked atomic.Bool
	publication, err := directory.Publish(ctx, descriptor, PublishOptions{
		Namespace: "example.host", Authorize: allowRequest,
		BeforeRenew: func(context.Context) error {
			if revoked.Load() {
				return plugin.ErrDenied
			}
			return nil
		},
		Invoke: func(ctx context.Context, req plugin.Request) (plugin.Response, error) {
			if string(req.Payload) == `"wait"` {
				entered <- struct{}{}
				<-ctx.Done()
				return plugin.Response{}, ctx.Err()
			}
			return echo(ctx, req)
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	defer publication.Close()
	want := Selection{Identity: descriptor.Identity, Contract: descriptor.Contracts[0].ContractRef}
	ad, err := directory.Discover(ctx, want, reviewDescriptor(descriptor))
	if err != nil {
		t.Fatal(err)
	}
	// Surviving the initial lease proves renewal is independent of individual calls.
	time.Sleep(3200 * time.Millisecond)
	if _, err := directory.Discover(ctx, want, reviewDescriptor(descriptor)); err != nil {
		t.Fatalf("renewal: %v", err)
	}
	session, err := directory.Connect(ctx, engine, want, ConnectOptions{Verify: reviewDescriptor(descriptor), Authorize: allowRequest})
	if err != nil {
		t.Fatal(err)
	}
	defer session.Abort()
	var wg sync.WaitGroup
	for i := 0; i < 6; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			out, err := session.Call(ctx, want.Contract, "read", json.RawMessage(`"concurrent"`))
			if err != nil || string(out) != `"concurrent"` {
				t.Errorf("concurrent call: %s %v", out, err)
			}
		}()
	}
	wg.Wait()
	call, stop := context.WithCancel(ctx)
	done := make(chan error, 1)
	go func() { _, err := session.Call(call, want.Contract, "read", json.RawMessage(`"wait"`)); done <- err }()
	select {
	case <-entered:
	case <-ctx.Done():
		t.Fatal(ctx.Err())
	}
	started := time.Now()
	stop()
	select {
	case err := <-done:
		if err == nil {
			t.Fatal("canceled call succeeded")
		}
	case <-time.After(time.Second):
		t.Fatal("cancel did not interrupt native exchange")
	}
	if time.Since(started) > time.Second {
		t.Fatal("slow cancellation")
	}
	revoked.Store(true)
	select {
	case <-publication.Done():
		if publication.Wait() == nil {
			t.Fatal("renewal denial did not surface")
		}
	case <-time.After(7 * time.Second):
		t.Fatal("denied publication remained alive")
	}
	if _, err := os.Stat(ad.Socket); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("socket survived: %v", err)
	}
	if _, err := os.Stat(filepath.Dir(ad.Socket)); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("private directory survived: %v", err)
	}
	ads, err := directory.Advertisements(ctx)
	if err != nil || len(ads) != 0 {
		t.Fatalf("withdrawal: %+v %v", ads, err)
	}
}

func TestPeerNativeWireAdmission(t *testing.T) {
	lib, _ := testLibraries(t)
	ctx := context.Background()
	directory, err := NewDirectory(lib, filepath.Join(t.TempDir(), "ledger"))
	if err != nil {
		t.Fatal(err)
	}
	descriptor := testDescriptor("example/wire")
	var calls atomic.Int64
	publication, err := directory.Publish(ctx, descriptor, PublishOptions{Namespace: "example.host", Authorize: allowRequest, Invoke: func(ctx context.Context, r plugin.Request) (plugin.Response, error) {
		calls.Add(1)
		return echo(ctx, r)
	}})
	if err != nil {
		t.Fatal(err)
	}
	defer publication.Close()
	ads, err := directory.Advertisements(ctx)
	if err != nil || len(ads) != 1 {
		t.Fatalf("list: %+v %v", ads, err)
	}
	ad := ads[0]
	for _, tc := range []struct {
		name, headers string
		want          int
	}{
		{"wrong-session", "Ext-Peer-Session: wrong\r\nContent-Length: 0\r\n", 403},
		{"oversized", "Ext-Peer-Session: " + ad.Session.ID + "\r\nContent-Length: 999999999\r\n", 403},
		{"transfer-encoding", "Ext-Peer-Session: " + ad.Session.ID + "\r\nTransfer-Encoding: chunked\r\n", 400},
		{"duplicate-length", "Ext-Peer-Session: " + ad.Session.ID + "\r\nContent-Length: 0\r\nContent-Length: 0\r\n", 400},
	} {
		t.Run(tc.name, func(t *testing.T) {
			conn, err := net.Dial("unix", ad.Socket)
			if err != nil {
				t.Fatal(err)
			}
			defer conn.Close()
			conn.SetDeadline(time.Now().Add(time.Second))
			fmt.Fprintf(conn, "POST /call HTTP/1.1\r\n%s\r\n", tc.headers)
			response, err := http.ReadResponse(bufio.NewReader(conn), nil)
			if err != nil {
				t.Fatal(err)
			}
			defer response.Body.Close()
			if response.StatusCode != tc.want {
				t.Fatalf("status %d, want %d", response.StatusCode, tc.want)
			}
		})
	}
	if calls.Load() != 0 {
		t.Fatal("malformed input reached host invocation")
	}
	// Client-side endpoint authentication rejects a directory accessible by other users.
	if err := os.Chmod(filepath.Dir(ad.Socket), 0755); err != nil {
		t.Fatal(err)
	}
	_, err = directory.Discover(ctx, Selection{Identity: descriptor.Identity, Contract: descriptor.Contracts[0].ContractRef}, reviewDescriptor(descriptor))
	os.Chmod(filepath.Dir(ad.Socket), 0700)
	if !errors.Is(err, plugin.ErrDenied) {
		t.Fatalf("unsafe endpoint: %v", err)
	}
}

func TestPeerNativeLedgerForwarding(t *testing.T) {
	_, engine := testLibraries(t)
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	config := map[string]any{"mode": "server", "namespace": "example.native", "descriptor": testDescriptor("example/native"), "ledger_library": os.Getenv("EXT_LEDGER_LIBRARY"), "ledger_path": filepath.Join(t.TempDir(), "ledger")}
	obj, err := engine.Objects().Open("peer", config, library.Handlers{"peer_review": func(json.RawMessage) (any, error) { return nil, nil }, "peer_renew": func(json.RawMessage) (any, error) { return nil, nil }})
	if err != nil {
		t.Fatal(err)
	}
	defer obj.Close()
	if err := obj.Call("start", nil, nil); err != nil {
		t.Fatal(err)
	}
	ready, err := await(ctx, obj, true)
	if err != nil {
		t.Fatal(err)
	}
	directory, err := engine.Objects().Open("peer", map[string]any{"mode": "directory", "ledger_library": config["ledger_library"], "ledger_path": config["ledger_path"]}, nil)
	if err != nil {
		t.Fatal(err)
	}
	defer directory.Close()
	if err := directory.Call("start", map[string]any{"operation": "list"}, nil); err != nil {
		t.Fatal(err)
	}
	result, err := await(ctx, directory, false)
	if err != nil {
		t.Fatal(err)
	}
	var ads []wireAdvertisement
	if err := json.Unmarshal(result.Result, &ads); err != nil || len(ads) != 1 || ads[0].Session != ready.Advertisement.Session {
		t.Fatalf("native list: %s %v", result.Result, err)
	}
	if err := directory.Call("stop", nil, nil); err != nil {
		t.Fatal(err)
	}
	result, err = await(ctx, directory, false)
	if err != nil || result.State != "closed" {
		t.Fatalf("stop: %+v %v", result, err)
	}
	if err := obj.Call("stop", nil, nil); err != nil {
		t.Fatal(err)
	}
	if _, err := await(ctx, obj, false); err != nil {
		t.Fatal(err)
	}
}

func TestPeerPublicationCollisionPreservesOwner(t *testing.T) {
	lib, _ := testLibraries(t)
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	directory, err := NewDirectory(lib, filepath.Join(t.TempDir(), "ledger"))
	if err != nil {
		t.Fatal(err)
	}
	desc := testDescriptor("example/collision")
	opts := PublishOptions{Namespace: "example.host", SessionID: "fixed-generation", Authorize: allowRequest, Invoke: echo}
	owner, err := directory.Publish(ctx, desc, opts)
	if err != nil {
		t.Fatal(err)
	}
	defer owner.Close()
	collision, err := directory.Publish(ctx, desc, opts)
	if err == nil {
		collision.Close()
		t.Fatal("second endpoint acquired the same generation")
	}
	if _, err := directory.Discover(ctx, Selection{Identity: desc.Identity, Contract: desc.Contracts[0].ContractRef}, reviewDescriptor(desc)); err != nil {
		t.Fatalf("failed publication withdrew the owner: %v", err)
	}
}
