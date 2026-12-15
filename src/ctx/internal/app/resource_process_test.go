package app

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"testing"
	"time"

	plugin "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/home"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/store"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/storelayout"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/trust"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
)

func resourceFixture() int {
	var d plugin.Descriptor
	if json.Unmarshal([]byte(os.Getenv("EXT_CTX_RESOURCE_FIXTURE")), &d) != nil {
		return 2
	}
	err := jsonline.ServeFunc(context.Background(), d, func(ctx context.Context, _ string, input json.RawMessage) (any, error) {
		if string(input) == `"wait"` {
			<-ctx.Done()
			return nil, ctx.Err()
		}
		return map[string]bool{"ok": true}, nil
	}, jsonline.FuncOptions{})
	if err != nil {
		return 1
	}
	return 0
}

// Fixture guests exercise resource launch and trust, without touching desktop APIs.
func TestResourceProcessGraph(t *testing.T) {
	if os.Getenv("EXT_PLEDGE_LIBRARY") == "" {
		t.Skip("requires EXT_PLEDGE_LIBRARY")
	}
	if runtime.GOOS != "darwin" && runtime.GOOS != "windows" {
		t.Skip("resource guests are selected only on Darwin and Windows")
	}
	t.Setenv("EXT_HOME", t.TempDir())
	id, protocol, ref := "system.surface."+runtime.GOOS, surfaceGuestProtocol, surfaceGuestContract
	open := func(ctx context.Context) (*plugin.Session, func(), error) {
		b, close, err := openSurfaceBackend(ctx)
		return b.session, close, err
	}
	if runtime.GOOS == "windows" {
		id, protocol, ref = clipboardGuestID("windows"), clipboardProtocol, clipboardContract
		open = func(ctx context.Context) (*plugin.Session, func(), error) {
			b, close, err := openClipboardBackend(ctx)
			if err != nil {
				return nil, nil, err
			}
			return b.(clipboardGuestBackend).session, close, nil
		}
	}
	dir := t.TempDir()
	_, err := store.SealExecutable(store.ExecutablePackage{Descriptor: plugin.Descriptor{APIVersion: plugin.APIVersion, Identity: plugin.Identity{ID: id, Version: "1.0.0"}, Contracts: []plugin.Contract{{ContractRef: ref, Operations: []plugin.Operation{{Name: "probe"}}}}}, Protocol: protocol, Binary: os.Args[0], OutputDir: filepath.Join(dir, "package"), OS: runtime.GOOS, Arch: runtime.GOARCH})
	if err != nil {
		t.Fatal(err)
	}
	s, err := store.NewWithLayout(home.Packages(), store.Limits{}, storelayout.Ext())
	if err != nil {
		t.Fatal(err)
	}
	installed, err := s.Install(filepath.Join(dir, "package"))
	if err != nil {
		t.Fatal(err)
	}
	descriptor, _ := json.Marshal(installed.Manifest.Descriptor)
	t.Setenv("EXT_CTX_RESOURCE_FIXTURE", string(descriptor))
	if _, _, err = open(context.Background()); !errors.Is(err, plugin.ErrDenied) {
		t.Fatalf("untrusted: %v", err)
	}
	digest, err := installed.Digest()
	if err != nil {
		t.Fatal(err)
	}
	trusted, err := trust.New(filepath.Join(home.Packages(), ".package-trust.json"))
	if err != nil {
		t.Fatal(err)
	}
	if err = trusted.Record("ext.command/v1", id, digest); err != nil {
		t.Fatal(err)
	}
	session, close, err := open(context.Background())
	if err != nil {
		t.Fatal(err)
	}
	defer close()
	if _, err = session.Call(context.Background(), ref, "probe", json.RawMessage(`{}`)); err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 100*time.Millisecond)
	defer cancel()
	if _, err = session.Call(ctx, ref, "probe", json.RawMessage(`"wait"`)); err == nil {
		t.Fatal("call ignored deadline")
	}
	close()
	session, close, err = open(context.Background())
	if err != nil {
		t.Fatal(err)
	}
	defer close()
	if err = trusted.Revoke("ext.command/v1", id); err != nil {
		t.Fatal(err)
	}
	if _, err = session.Call(context.Background(), ref, "probe", json.RawMessage(`{}`)); !errors.Is(err, plugin.ErrDenied) {
		t.Fatalf("revoked: %v", err)
	}
}
