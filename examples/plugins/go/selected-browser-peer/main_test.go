package main

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
)

func TestNativeMessageBoundsAndVersion(t *testing.T) {
	for _, size := range []uint32{0, maxNativeMessage + 1} {
		var header [4]byte
		binary.NativeEndian.PutUint32(header[:], size)
		if _, err := readNative(bytes.NewReader(header[:])); !errors.Is(err, plugin.ErrInvalid) {
			t.Fatalf("read size %d: %v", size, err)
		}
	}
	var output bytes.Buffer
	err := writeNative(&output, nativeMessage{Type: "result", Value: json.RawMessage(`"` + strings.Repeat("x", maxNativeMessage) + `"`)})
	if !errors.Is(err, plugin.ErrInvalid) || output.Len() != 0 {
		t.Fatalf("oversized write: %v, wrote %d bytes", err, output.Len())
	}
	for _, raw := range []string{
		`{"version":"ext.web.peer/v1","type":"hello","type":"result"}`,
		`{"version":"ext.web.peer/v2","type":"hello","methods":[]}`,
	} {
		var header [4]byte
		binary.NativeEndian.PutUint32(header[:], uint32(len(raw)))
		body := append(header[:], []byte(raw)...)
		if _, err := readNative(bytes.NewReader(body)); err == nil {
			t.Fatalf("accepted malformed message %q", raw)
		}
	}
}

func TestVerifyRequestRejectsAmbiguousCredentials(t *testing.T) {
	path := filepath.Join(t.TempDir(), "credential")
	credential := base64.RawURLEncoding.EncodeToString(bytes.Repeat([]byte{7}, 32))
	if err := os.WriteFile(path, []byte(credential), 0o600); err != nil {
		t.Fatal(err)
	}
	for _, input := range []string{
		`{"credential":"` + credential + `"}`,
		`{"credential":"` + credential + `","credential":"` + credential + `","input":{}}`,
		`{"credential":"` + credential + `","caller":"forged","input":{}}`,
		`{"credential":"wrong","input":{}}`,
	} {
		if _, err := verifyRequest(path, json.RawMessage(input)); !errors.Is(err, plugin.ErrDenied) {
			t.Fatalf("authorization accepted malformed request: %v", err)
		}
	}
	input, err := verifyRequest(path, json.RawMessage(`{"credential":"`+credential+`","input":{"value":1}}`))
	if err != nil || string(input) != `{"value":1}` {
		t.Fatalf("credential was not stripped: %s, %v", input, err)
	}
	if err := os.Chmod(path, 0o644); err != nil {
		t.Fatal(err)
	}
	if _, err := readCredential(path); err == nil {
		t.Fatal("accepted a readable-by-others credential file")
	}
}

func TestNativeRelayCancelsAnInFlightCall(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	nativeIn, browserOut := io.Pipe()
	defer browserOut.Close()
	browserIn, nativeOut := io.Pipe()
	defer browserIn.Close()
	relay := openBrowserRelay(ctx, nativeIn, nativeOut)
	received := make(chan error, 1)
	entered := make(chan struct{})
	go func() {
		methods := []string{"capabilities"}
		if err := writeNative(browserOut, nativeMessage{Type: "hello", Methods: &methods}); err != nil {
			received <- err
			return
		}
		frame, err := readNative(browserIn)
		if err != nil {
			received <- err
			return
		}
		close(entered)
		abort, err := readNative(browserIn)
		if err == nil && (frame.Type != "call" || abort.Type != "cancel" || abort.ID != frame.ID) {
			err = errors.New("did not cancel the correlated call")
		}
		received <- err
	}()
	select {
	case <-ctx.Done():
		t.Fatal(ctx.Err())
	case <-relay.hello:
	}
	request, abort := context.WithCancel(ctx)
	defer abort()
	result := make(chan error, 1)
	go func() {
		_, err := relay.invoke(request, "capabilities", json.RawMessage(`{}`))
		result <- err
	}()
	select {
	case <-entered:
		abort()
	case <-ctx.Done():
		t.Fatal(ctx.Err())
	}
	select {
	case err := <-result:
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("invocation cancel: %v", err)
		}
	case <-ctx.Done():
		t.Fatal(ctx.Err())
	}
	select {
	case err := <-received:
		if err != nil {
			t.Fatal(err)
		}
	case <-ctx.Done():
		t.Fatal(ctx.Err())
	}
}

func TestCPeerToBrowserNativePort(t *testing.T) {
	if os.Getenv("EXT_PLUGIN_LIBRARY") == "" || os.Getenv("EXT_LEDGER_LIBRARY") == "" {
		t.Skip("set EXT_PLUGIN_LIBRARY and EXT_LEDGER_LIBRARY to exercise the C peer")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 12*time.Second)
	defer cancel()
	dir := t.TempDir()
	directory, err := openDirectory(os.Getenv("EXT_LEDGER_LIBRARY"), filepath.Join(dir, "ledger"))
	if err != nil {
		t.Fatal(err)
	}
	identity := plugin.Identity{ID: "fixture/selected-browser", Revision: "fixture-1"}
	credentialPath := filepath.Join(dir, "credential")
	oldPath := filepath.Join(dir, "old")
	setCredential := func(path string, marker byte) {
		t.Helper()
		token := base64.RawURLEncoding.EncodeToString(bytes.Repeat([]byte{marker}, 32))
		if err := os.WriteFile(path, []byte(token), 0o600); err != nil {
			t.Fatal(err)
		}
	}
	setCredential(credentialPath, 7)
	setCredential(oldPath, 7)

	nativeIn, browserOut := io.Pipe()
	defer browserOut.Close()
	browserIn, nativeOut := io.Pipe()
	defer browserIn.Close()
	stopped := make(chan error, 1)
	var calls atomic.Int32
	go func() { stopped <- serve(ctx, directory, identity, credentialPath, nativeIn, nativeOut) }()
	browserDone := make(chan error, 1)
	go func() {
		browserDone <- fixtureBrowser(browserIn, browserOut, &calls)
	}()
	ticker := time.NewTicker(10 * time.Millisecond)
	defer ticker.Stop()
	for {
		peers, err := directory.Advertisements(ctx)
		if err != nil {
			t.Fatal(err)
		}
		if len(peers) != 0 {
			break
		}
		select {
		case err := <-stopped:
			t.Fatalf("publisher stopped before registration: %v", err)
		case err := <-browserDone:
			t.Fatalf("browser fixture stopped before registration: %v", err)
		case <-ticker.C:
		case <-ctx.Done():
			t.Fatal(ctx.Err())
		}
	}

	want := json.RawMessage(`{"selected":true}`)
	got, err := call(ctx, directory, identity, "capabilities", oldPath, want)
	if err != nil || string(got) != string(want) {
		t.Fatalf("through C peer and native port: %s, %v", got, err)
	}
	setCredential(credentialPath, 8)
	_, err = call(ctx, directory, identity, "capabilities", oldPath, want)
	var denied *plugin.RemoteError
	if !errors.As(err, &denied) || denied.Code != "denied" || calls.Load() != 1 {
		t.Fatalf("revoked credential reached browser, calls %d, error %v", calls.Load(), err)
	}
	got, err = call(ctx, directory, identity, "capabilities", credentialPath, want)
	if err != nil || string(got) != string(want) || calls.Load() != 2 {
		t.Fatalf("rotated credential: %s, calls %d, error %v", got, calls.Load(), err)
	}
	if err := browserOut.Close(); err != nil {
		t.Fatal(err)
	}
	select {
	case err := <-stopped:
		if err != nil {
			t.Fatal(err)
		}
	case <-ctx.Done():
		t.Fatal(ctx.Err())
	}
	ads, err := directory.Advertisements(ctx)
	if err != nil || len(ads) != 0 {
		t.Fatalf("port disconnect left a registration: %v, error %v", ads, err)
	}
}

func fixtureBrowser(in io.Reader, out io.Writer, calls *atomic.Int32) error {
	methods := []string{"capabilities"}
	if err := writeNative(out, nativeMessage{Type: "hello", Methods: &methods}); err != nil {
		return err
	}
	hello, err := readNative(in)
	if err != nil {
		return err
	}
	if hello.Type != "hello" || hello.Methods == nil || len(*hello.Methods) != 0 {
		return errors.New("invalid native hello")
	}
	for {
		frame, err := readNative(in)
		if err != nil {
			return err
		}
		var value browserInput
		if err := plugin.Decode(frame.Value, &value); err != nil {
			return err
		}
		if frame.Type != "call" || frame.Method != "capabilities" || value.Deadline <= time.Now().UnixMilli() {
			return errors.New("invalid native call")
		}
		calls.Add(1)
		if err := writeNative(out, nativeMessage{Type: "result", ID: frame.ID, Value: value.Input}); err != nil {
			return err
		}
	}
}
