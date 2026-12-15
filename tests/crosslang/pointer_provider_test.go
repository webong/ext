//go:build darwin || windows

package crosslang_test

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"testing"
	"time"

	native "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/host/store"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/storelayout"
)

// The same installed-provider test runs on both platforms. It intentionally
// launches with an empty display grant and never injects native input.
func TestPointerProviderThroughExtHost(t *testing.T) {
	source := os.Getenv("EXT_POINTER_PACKAGE")
	if source == "" {
		t.Skip("set EXT_POINTER_PACKAGE to a sealed platform pointer package")
	}
	packages, err := store.NewWithLayout(filepath.Join(t.TempDir(), "packages"), store.Limits{}, storelayout.Ext())
	if err != nil {
		t.Fatal(err)
	}
	installed, err := packages.Install(source)
	if err != nil {
		t.Fatal(err)
	}
	binary, err := installed.Executable()
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	session, err := native.OpenProcess(ctx, installed.Manifest.Descriptor, native.LaunchOptions{
		ProcessOptions: native.ProcessOptions{Executable: binary, Arguments: []string{"run"}, Environment: []string{"EXT_POINTER_DISPLAY_ID="}},
		Directory:      installed.Directory,
	}, plugin.Options{
		Verify: func(context.Context, plugin.Descriptor) error { return installed.Verify() },
		Authorize: func(_ context.Context, request plugin.Request) error {
			if request.Contract.Name != "system.pointer" || request.Contract.Version != "v1" {
				return plugin.ErrDenied
			}
			return nil
		},
		Timeout: 5 * time.Second,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer func() {
		closeCtx, closeCancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer closeCancel()
		if err := session.Close(closeCtx); err != nil {
			t.Errorf("close pointer provider: %v", err)
		}
	}()
	call := func(operation string, input any) (json.RawMessage, error) {
		payload, err := json.Marshal(input)
		if err != nil {
			return nil, err
		}
		return session.Call(ctx, plugin.ContractRef{Name: "system.pointer", Version: "v1"}, operation, payload)
	}
	result, err := call("displays", map[string]any{})
	if err != nil {
		t.Fatalf("describe native displays: %v; stderr=%q", err, session.Stderr())
	}
	var capabilities struct {
		Displays             []json.RawMessage `json:"displays"`
		Operations           []string          `json:"operations"`
		Buttons              []string          `json:"buttons"`
		ScrollUnit           string            `json:"scrollUnit"`
		MaxLeaseMilliseconds int               `json:"maxLeaseMilliseconds"`
		MaxScrollDelta       int               `json:"maxScrollDelta"`
	}
	if err := json.Unmarshal(result, &capabilities); err != nil {
		t.Fatal(err)
	}
	if len(capabilities.Displays) == 0 || len(capabilities.Operations) != 5 || len(capabilities.Buttons) != 3 ||
		capabilities.MaxLeaseMilliseconds != 60000 || capabilities.MaxScrollDelta != 1000000 ||
		(capabilities.ScrollUnit != "pixel" && capabilities.ScrollUnit != "wheel-ticks") {
		t.Fatalf("invalid capability bounds: %s", result)
	}
	fixture, err := os.ReadFile(filepath.Join("..", "fixtures", "system", "pointer", "v1", "cases.json"))
	if err != nil {
		t.Fatal(err)
	}
	var cases struct {
		Leases []struct {
			Value int
			Valid bool
		}
	}
	if err := json.Unmarshal(fixture, &cases); err != nil {
		t.Fatal(err)
	}
	for _, sample := range cases.Leases {
		lease := sample.Value
		_, err := call("session.open", map[string]any{"display": capabilities.Displays[0], "operations": []string{"move"}, "leaseMilliseconds": lease})
		want := "denied"
		if !sample.Valid {
			want = "invalid"
		}
		var remote *plugin.RemoteError
		if !errors.As(err, &remote) || remote.Code != want {
			t.Fatalf("lease %d: want %s, got %v", lease, want, err)
		}
	}
	_, err = call("displays", map[string]any{"display": "untrusted override"})
	var remote *plugin.RemoteError
	if !errors.As(err, &remote) || remote.Code != "invalid" {
		t.Fatalf("unknown display field: %v", err)
	}
	t.Log("Installed native provider: verified descriptor, bounded display capabilities, default owner denial and invalid-field rejection")
}
