// The Agenda recovery fixture installs only a marker in the test directory.
package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"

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
	executable, err := os.Executable()
	if err != nil {
		return err
	}
	data, err := os.ReadFile(filepath.Join(filepath.Dir(executable), "plugin.json"))
	if err != nil {
		return err
	}
	var manifest packagekit.Manifest
	if err := json.Unmarshal(data, &manifest); err != nil {
		return err
	}
	return jsonline.ServeFunc(context.Background(), manifest.Descriptor, invoke, jsonline.FuncOptions{})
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
