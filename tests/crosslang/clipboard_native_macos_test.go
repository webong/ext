//go:build darwin

package crosslang_test

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	native "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/host/store"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/storelayout"
)

const clipboardContractName = "ext.system.clipboard"
const clipboardContractVersion = "v1"
const clipboardTestFormat = "public.utf8-plain-text"
const clipboardTestMaximum = 64

type clipboardHostClient struct {
	session   *native.Session
	events    *[]plugin.Event
	mu        *sync.Mutex
	closeOnce sync.Once
	closeErr  error
}

type clipboardPolicy struct {
	read  bool
	write bool
}

type clipboardRepresentation struct {
	Format string `json:"format"`
	Data   []byte `json:"data"`
}

type clipboardItem struct {
	Representations []clipboardRepresentation `json:"representations"`
}

type clipboardSnapshot struct {
	Generation string          `json:"generation"`
	Items      []clipboardItem `json:"items"`
}

type clipboardReceipt struct {
	Generation string `json:"generation"`
	Dispatch   string `json:"dispatch"`
}

type clipboardReadRequest struct {
	MaxBytes int      `json:"max_bytes"`
	Formats  []string `json:"formats"`
}

type clipboardWriteRequest struct {
	ExpectedGeneration string          `json:"expected_generation"`
	MaxBytes           int             `json:"max_bytes"`
	Formats            []string        `json:"formats"`
	Items              []clipboardItem `json:"items"`
}

func TestClipboardNativeGuestThroughExtHost(t *testing.T) {
	packagePath := os.Getenv("EXT_MACOS_CLIPBOARD_PACKAGE")
	if packagePath == "" {
		t.Skip("run scripts/clipboard-macos.sh to build the macOS guest package and Ext host")
	}
	if _, err := os.Stat(filepath.Join(packagePath, "ext.json")); err != nil {
		t.Fatalf("clipboard package %q: %v", packagePath, err)
	}

	storeRoot := filepath.Join(t.TempDir(), "packages")
	packages, err := store.NewWithLayout(storeRoot, store.Limits{}, storelayout.Ext())
	if err != nil {
		t.Fatal(err)
	}
	installed, err := packages.Install(packagePath)
	if err != nil {
		t.Fatal(err)
	}

	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	targetCreator := openClipboardHost(t, ctx, installed, "private", clipboardPolicy{})
	resource := targetCreator.resource(t, ctx)
	controlCreator := openClipboardHost(t, ctx, installed, "private", clipboardPolicy{})
	control := controlCreator.resource(t, ctx)
	t.Cleanup(func() {
		for _, board := range []string{resource, control} {
			cleanupCtx, cleanupCancel := context.WithTimeout(context.Background(), 10*time.Second)
			client := openClipboardHost(t, cleanupCtx, installed, board, clipboardPolicy{write: true})
			generation := client.generation(t, cleanupCtx)
			var receipt clipboardReceipt
			err := client.call(cleanupCtx, "clear", struct {
				ExpectedGeneration string `json:"expected_generation"`
			}{generation}, &receipt)
			if err != nil {
				t.Errorf("clear fixture pasteboard: %v", err)
			}
			if err := client.close(cleanupCtx); err != nil {
				t.Errorf("close clipboard cleanup host: %v", err)
			}
			cleanupCancel()
		}
	})

	controlWriter := openClipboardHost(t, ctx, installed, control, clipboardPolicy{write: true})
	controlGeneration := controlWriter.generation(t, ctx)
	controlWriter.write(t, ctx, controlGeneration, "control-value", clipboardTestMaximum)

	reader := openClipboardHost(t, ctx, installed, resource, clipboardPolicy{read: true})
	if snapshot := reader.read(t, ctx, clipboardTestMaximum, []string{clipboardTestFormat}, ""); len(snapshot.Items) != 0 {
		t.Fatalf("new named resource was not empty: %+v", snapshot.Items)
	}
	if err := reader.writeError(ctx, reader.generation(t, ctx), "read-only", clipboardTestMaximum); !errors.Is(err, plugin.ErrDenied) {
		t.Fatalf("read-only host authorized write: %v", err)
	}
	if err := reader.readError(ctx, clipboardTestMaximum, []string{"public.html"}); !errors.Is(err, plugin.ErrDenied) {
		t.Fatalf("read outside the owner's supported format was authorized: %v", err)
	}

	writer := openClipboardHost(t, ctx, installed, resource, clipboardPolicy{write: true})
	if err := writer.readError(ctx, clipboardTestMaximum, []string{clipboardTestFormat}); !errors.Is(err, plugin.ErrDenied) {
		t.Fatalf("write-only host authorized read: %v", err)
	}
	initial := writer.generation(t, ctx)
	writer.write(t, ctx, initial, "approved clipboard value", clipboardTestMaximum)
	assertClipboardRemoteCode(t, writer.writeError(ctx, writer.generation(t, ctx), strings.Repeat("x", clipboardTestMaximum+1), clipboardTestMaximum), "too_large")
	if err := writer.writeError(ctx, writer.generation(t, ctx), "host byte limit", clipboardTestMaximum+1); !errors.Is(err, plugin.ErrDenied) {
		t.Fatalf("request above the owner's byte limit was authorized: %v", err)
	}

	otherWriter := openClipboardHost(t, ctx, installed, resource, clipboardPolicy{write: true})
	otherGeneration := otherWriter.generation(t, ctx)
	writerGeneration := writer.generation(t, ctx)
	if otherGeneration != writerGeneration {
		t.Fatalf("generation differs between Ext host sessions: %q != %q", otherGeneration, writerGeneration)
	}
	otherWriter.write(t, ctx, otherGeneration, "newer clipboard value", clipboardTestMaximum)
	assertClipboardRemoteCode(t, writer.writeError(ctx, initial, "stale clipboard value", clipboardTestMaximum), "changed")

	if snapshot := reader.read(t, ctx, clipboardTestMaximum, []string{clipboardTestFormat}, ""); clipboardText(snapshot) != "newer clipboard value" {
		t.Fatalf("selected named resource = %q", clipboardText(snapshot))
	}
	controlReader := openClipboardHost(t, ctx, installed, control, clipboardPolicy{read: true})
	if got := clipboardText(controlReader.read(t, ctx, clipboardTestMaximum, []string{clipboardTestFormat}, "")); got != "control-value" {
		t.Fatalf("unselected control resource changed: %q", got)
	}

	for _, client := range []*clipboardHostClient{targetCreator, controlCreator, controlWriter, reader, writer, otherWriter, controlReader} {
		stderr := client.session.Stderr()
		if err := client.close(ctx); err != nil {
			t.Errorf("close Ext host: %v", err)
		}
		if strings.Contains(stderr, "approved clipboard value") || strings.Contains(stderr, "newer clipboard value") {
			t.Errorf("clipboard payload leaked to guest diagnostics: %q", stderr)
		}
		client.mu.Lock()
		encoded, marshalErr := json.Marshal(*client.events)
		client.mu.Unlock()
		if marshalErr != nil || strings.Contains(string(encoded), "approved clipboard value") || strings.Contains(string(encoded), "newer clipboard value") {
			t.Errorf("clipboard payload leaked to Ext diagnostic events: %s (%v)", encoded, marshalErr)
		}
	}
}

func openClipboardHost(t *testing.T, ctx context.Context, installed store.Installed, resource string, policy clipboardPolicy) *clipboardHostClient {
	t.Helper()
	executable, err := installed.Executable()
	if err != nil {
		t.Fatal(err)
	}
	events := []plugin.Event{}
	mu := &sync.Mutex{}
	session, err := native.OpenProcess(ctx, installed.Manifest.Descriptor, native.LaunchOptions{
		ProcessOptions: native.ProcessOptions{
			Executable: executable,
			Arguments:  []string{"run"},
			Environment: []string{
				"EXT_CLIPBOARD_PASTEBOARD=" + resource,
			},
		},
		Directory: installed.Directory,
	}, plugin.Options{
		Verify: func(_ context.Context, _ plugin.Descriptor) error { return installed.Verify() },
		Authorize: func(_ context.Context, request plugin.Request) error {
			if request.Contract.Name != clipboardContractName || request.Contract.Version != clipboardContractVersion {
				return plugin.ErrDenied
			}
			switch request.Operation {
			case "status", "generation":
				return nil
			case "read":
				if !policy.read {
					return plugin.ErrDenied
				}
			case "write", "clear":
				if !policy.write {
					return plugin.ErrDenied
				}
			default:
				return plugin.ErrDenied
			}
			if request.Operation == "read" || request.Operation == "write" {
				var bounds clipboardReadRequest
				if err := json.Unmarshal(request.Payload, &bounds); err != nil || bounds.MaxBytes <= 0 || bounds.MaxBytes > clipboardTestMaximum ||
					len(bounds.Formats) == 0 || len(bounds.Formats) > 1 || bounds.Formats[0] != clipboardTestFormat {
					return plugin.ErrDenied
				}
			}
			return nil
		},
		Observer: func(_ context.Context, event plugin.Event) {
			mu.Lock()
			events = append(events, event)
			mu.Unlock()
		},
		Timeout: 10 * time.Second,
	})
	if err != nil {
		t.Fatalf("open Ext clipboard guest: %v", err)
	}
	client := &clipboardHostClient{session: session, events: &events, mu: mu}
	t.Cleanup(func() {
		closeCtx, closeCancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer closeCancel()
		if err := client.close(closeCtx); err != nil {
			t.Errorf("close Ext clipboard guest: %v", err)
		}
	})
	return client
}

func (c *clipboardHostClient) call(ctx context.Context, operation string, input, output any) error {
	encoded, err := json.Marshal(input)
	if err != nil {
		return err
	}
	result, err := c.session.Call(ctx, plugin.ContractRef{Name: clipboardContractName, Version: clipboardContractVersion}, operation, encoded)
	if err != nil {
		return err
	}
	if output != nil {
		return json.Unmarshal(result, output)
	}
	return nil
}

func (c *clipboardHostClient) generation(t *testing.T, ctx context.Context) string {
	t.Helper()
	var result struct {
		Generation string `json:"generation"`
	}
	if err := c.call(ctx, "generation", struct{}{}, &result); err != nil {
		t.Fatal(err)
	}
	if result.Generation == "" {
		t.Fatal("generation is empty")
	}
	return result.Generation
}

func (c *clipboardHostClient) resource(t *testing.T, ctx context.Context) string {
	t.Helper()
	var result struct {
		Resource string `json:"resource"`
	}
	if err := c.call(ctx, "status", struct{}{}, &result); err != nil {
		t.Fatalf("clipboard status: %v; guest stderr: %q", err, c.session.Stderr())
	}
	if result.Resource == "" {
		t.Fatal("clipboard resource is empty")
	}
	return result.Resource
}

func (c *clipboardHostClient) read(t *testing.T, ctx context.Context, maxBytes int, formats []string, wantCode string) clipboardSnapshot {
	t.Helper()
	var result clipboardSnapshot
	err := c.call(ctx, "read", clipboardReadRequest{MaxBytes: maxBytes, Formats: formats}, &result)
	checkClipboardError(t, err, wantCode)
	return result
}

func (c *clipboardHostClient) readError(ctx context.Context, maxBytes int, formats []string) error {
	var result clipboardSnapshot
	return c.call(ctx, "read", clipboardReadRequest{MaxBytes: maxBytes, Formats: formats}, &result)
}

func (c *clipboardHostClient) write(t *testing.T, ctx context.Context, generation, value string, maxBytes int) clipboardReceipt {
	t.Helper()
	var result clipboardReceipt
	input := clipboardWriteRequest{
		ExpectedGeneration: generation,
		MaxBytes:           maxBytes,
		Formats:            []string{clipboardTestFormat},
		Items:              []clipboardItem{{Representations: []clipboardRepresentation{{Format: clipboardTestFormat, Data: []byte(value)}}}},
	}
	err := c.call(ctx, "write", input, &result)
	checkClipboardError(t, err, "")
	return result
}

func (c *clipboardHostClient) writeError(ctx context.Context, generation, value string, maxBytes int) error {
	input := clipboardWriteRequest{
		ExpectedGeneration: generation,
		MaxBytes:           maxBytes,
		Formats:            []string{clipboardTestFormat},
		Items:              []clipboardItem{{Representations: []clipboardRepresentation{{Format: clipboardTestFormat, Data: []byte(value)}}}},
	}
	return c.call(ctx, "write", input, nil)
}

func (c *clipboardHostClient) close(ctx context.Context) error {
	c.closeOnce.Do(func() { c.closeErr = c.session.Close(ctx) })
	return c.closeErr
}

func assertClipboardRemoteCode(t *testing.T, err error, wantCode string) {
	t.Helper()
	var remote *plugin.RemoteError
	if !errors.As(err, &remote) || remote.Code != wantCode {
		t.Fatalf("expected clipboard error %q; got %v", wantCode, err)
	}
}

func checkClipboardError(t *testing.T, err error, wantCode string) {
	t.Helper()
	if wantCode == "" {
		if err != nil {
			t.Fatal(err)
		}
		return
	}
	var remote *plugin.RemoteError
	if !errors.As(err, &remote) || remote.Code != wantCode {
		t.Fatalf("expected clipboard error %q; got %v", wantCode, err)
	}
}

func clipboardText(snapshot clipboardSnapshot) string {
	if len(snapshot.Items) != 1 || len(snapshot.Items[0].Representations) != 1 {
		return ""
	}
	return string(snapshot.Items[0].Representations[0].Data)
}
