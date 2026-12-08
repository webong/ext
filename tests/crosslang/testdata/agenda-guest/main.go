// The Agenda recovery fixture installs only a marker in the test directory.
package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"

	"github.com/webong/ext/pkg/ext-go/engine/plugin"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
)

func main() {
	if err := serve(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func serve() error {
	manifestPath := "package/plugin.json"
	if runtime.GOOS != "wasip1" {
		executable, err := os.Executable()
		if err != nil {
			return err
		}
		manifestPath = filepath.Join(filepath.Dir(executable), "plugin.json")
	}
	data, err := os.ReadFile(manifestPath)
	if err != nil {
		return err
	}
	var manifest packagekit.Manifest
	if err := json.Unmarshal(data, &manifest); err != nil {
		return err
	}
	ctx := context.Background()
	guest, err := jsonline.NewFuncGuest(manifest.Descriptor, invoke, jsonline.FuncOptions{})
	if err != nil {
		return err
	}
	if runtime.GOOS == "wasip1" {
		return serveWASI(ctx, guest)
	}
	return jsonline.ServeStdio(ctx, guest)
}

// Answer each request before reading again. A blocking WASI stdin read holds the
// only guest execution thread.
func serveWASI(ctx context.Context, guest plugin.Endpoint) error {
	requests := json.NewDecoder(os.Stdin)
	responses := json.NewEncoder(os.Stdout)
	var hello plugin.Request
	if err := requests.Decode(&hello); err != nil {
		return err
	}
	if hello.Operation != "session.hello" || hello.ID != "hello" || hello.APIVersion != plugin.APIVersion {
		return plugin.ErrProtocol
	}
	descriptor, err := guest.Handshake(ctx)
	if err != nil {
		return err
	}
	payload, err := json.Marshal(descriptor)
	if err != nil {
		return err
	}
	if err := responses.Encode(plugin.Response{APIVersion: plugin.APIVersion, ID: hello.ID, Payload: payload}); err != nil {
		return err
	}
	for {
		var request plugin.Request
		err := requests.Decode(&request)
		if errors.Is(err, io.EOF) {
			return nil
		}
		if err != nil {
			return err
		}
		response, err := guest.Invoke(ctx, request)
		if err != nil {
			return err
		}
		if err := responses.Encode(response); err != nil {
			return err
		}
	}
}

func invoke(_ context.Context, operation string, payload json.RawMessage) (any, error) {
	var request struct {
		Marker string `json:"marker"`
		WorkID string `json:"work_id"`
	}
	if err := json.Unmarshal(payload, &request); err != nil {
		return nil, err
	}
	switch operation {
	case "agenda.recovery.install":
		file, err := os.OpenFile(request.Marker, os.O_WRONLY|os.O_CREATE|os.O_APPEND, 0600)
		if err != nil {
			return nil, err
		}
		_, err = file.WriteString(request.WorkID + "\n")
		if err := errors.Join(err, file.Sync(), file.Close()); err != nil {
			return nil, err
		}
	case "agenda.recovery.detect", "agenda.recovery.verify":
	default:
		return nil, fmt.Errorf("unexpected operation %q", operation)
	}
	data, err := os.ReadFile(request.Marker)
	if err != nil && !errors.Is(err, os.ErrNotExist) {
		return nil, err
	}
	return map[string]any{"installed": len(data) != 0, "marker": string(data)}, nil
}
