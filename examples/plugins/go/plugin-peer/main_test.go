//go:build darwin || linux

package main

import (
	"bufio"
	"context"
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	native "github.com/webong/ext/pkg/ext-go/cengine/plugin"
	"github.com/webong/ext/pkg/ext-go/cengine/plugin/peer"
	"github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
)

// The example runs as its own process outside the checkout; its application
// embeds Ext rather than invoking the CLI or hosting an installed package.
func TestEmbeddedPeer(t *testing.T) {
	if os.Getenv("EXT_PLUGIN_LIBRARY") == "" || os.Getenv("EXT_LEDGER_LIBRARY") == "" {
		t.Skip("run scripts/live-peer-acceptance.sh")
	}
	outside := t.TempDir()
	binary := filepath.Join(outside, "embedded-host")
	path := filepath.Join(outside, "ledger")
	build := exec.Command("go", "build", "-o", binary, ".")
	if out, err := build.CombinedOutput(); err != nil {
		t.Fatalf("build: %v: %s", err, out)
	}
	cmd := exec.Command(binary, "--ledger", path)
	cmd.Dir = outside
	cmd.Env = append(os.Environ(), "GOWORK=off")
	cmd.Stderr = os.Stderr
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatal(err)
	}
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	waited := false
	t.Cleanup(func() {
		if !waited {
			cmd.Process.Kill()
			cmd.Wait()
		}
	})
	ready := make(chan string, 1)
	go func() { line, _ := bufio.NewReader(stdout).ReadString('\n'); ready <- line }()
	select {
	case line := <-ready:
		if line != "ready\n" {
			t.Fatalf("readiness: %q", line)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("readiness timeout")
	}
	raw, err := library.Open(os.Getenv("EXT_LEDGER_LIBRARY"))
	if err != nil {
		t.Fatal(err)
	}
	lib, err := ledger.Bind(raw)
	if err != nil {
		t.Fatal(err)
	}
	directory, err := peer.NewDirectory(lib, path)
	if err != nil {
		t.Fatal(err)
	}
	engine, err := native.Default()
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	want := peer.Selection{Identity: plugin.Identity{ID: "example/embedded-go", Revision: "fixture-1"}, Contract: plugin.ContractRef{Name: "example.embedded", Version: "v1"}}
	session, err := directory.Connect(ctx, engine, want, peer.ConnectOptions{Verify: func(_ context.Context, ad peer.Advertisement) error {
		if ad.Descriptor.Identity != want.Identity {
			return plugin.ErrDenied
		}
		return nil
	}, Authorize: func(_ context.Context, req plugin.Request) error {
		if req.Operation != "status" {
			return plugin.ErrDenied
		}
		return nil
	}})
	if err != nil {
		t.Fatal(err)
	}
	defer session.Abort()
	result, err := session.Call(ctx, want.Contract, "status", json.RawMessage(`null`))
	if err != nil || string(result) != `{"owner":"go"}` {
		t.Fatalf("embedded call: %s %v", result, err)
	}
	ads, err := directory.Advertisements(ctx)
	if err != nil || len(ads) != 1 {
		t.Fatalf("list: %+v %v", ads, err)
	}
	if err := cmd.Process.Signal(os.Interrupt); err != nil {
		t.Fatal(err)
	}
	if err := cmd.Wait(); err != nil {
		t.Fatal(err)
	}
	waited = true
	adsAfter, err := directory.Advertisements(ctx)
	if err != nil || len(adsAfter) != 0 {
		t.Fatalf("withdrawal: %+v %v", adsAfter, err)
	}
	if _, err := os.Stat(ads[0].Socket); !os.IsNotExist(err) {
		t.Fatalf("socket cleanup: %v", err)
	}
}
