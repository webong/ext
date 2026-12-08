// The example guest appends one marker and can inspect it without changing it.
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
	var input struct{ Marker string }
	if err := json.Unmarshal(payload, &input); err != nil {
		return nil, err
	}
	switch operation {
	case "example.agenda.install":
		file, err := os.OpenFile(input.Marker, os.O_WRONLY|os.O_CREATE|os.O_APPEND, 0600)
		if err != nil {
			return nil, err
		}
		_, err = file.WriteString("installed\n")
		if err := errors.Join(err, file.Sync(), file.Close()); err != nil {
			return nil, err
		}
	case "example.agenda.verify":
	default:
		return nil, fmt.Errorf("unexpected operation %q", operation)
	}
	marker, err := os.ReadFile(input.Marker)
	return string(marker), err
}
