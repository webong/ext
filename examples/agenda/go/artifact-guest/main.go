// This teaching guest stages one bounded file. It knows no native installer.
package main

import (
	"context"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"

	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
)

func main() {
	exe, err := os.Executable()
	if err == nil {
		err = serve(filepath.Dir(exe))
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
func serve(dir string) error {
	data, err := os.ReadFile(filepath.Join(dir, "plugin.json"))
	if err != nil {
		return err
	}
	var m packagekit.Manifest
	if err = json.Unmarshal(data, &m); err != nil {
		return err
	}
	return jsonline.ServeFunc(context.Background(), m.Descriptor, invoke, jsonline.FuncOptions{})
}
func invoke(_ context.Context, operation string, payload json.RawMessage) (any, error) {
	var input struct {
		Source      string `json:"source"`
		Destination string `json:"destination"`
		SHA256      string `json:"sha256"`
	}
	if err := json.Unmarshal(payload, &input); err != nil {
		return nil, err
	}
	if !filepath.IsAbs(input.Destination) {
		return nil, errors.New("destination must be absolute")
	}
	switch operation {
	case "example.artifact.execute":
		if !filepath.IsAbs(input.Source) {
			return nil, errors.New("source must be absolute")
		}
		data, err := read(input.Source)
		if err != nil {
			return nil, err
		}
		if hash(data) != input.SHA256 {
			return nil, errors.New("source differs from approved content")
		}
		f, err := os.OpenFile(input.Destination, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
		if err != nil {
			return nil, err
		}
		_, err = f.Write(data)
		if err = errors.Join(err, f.Sync(), f.Close()); err != nil {
			return nil, err
		}
	case "example.artifact.inspect", "example.artifact.verify":
	default:
		return nil, errors.New("unknown operation")
	}
	data, err := read(input.Destination)
	if errors.Is(err, os.ErrNotExist) {
		return "absent", nil
	}
	if err != nil {
		return nil, err
	}
	return hash(data), nil
}
func read(path string) ([]byte, error) {
	info, err := os.Lstat(path)
	if err != nil {
		return nil, err
	}
	if !info.Mode().IsRegular() {
		return nil, errors.New("requires regular file")
	}
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	data, err := io.ReadAll(io.LimitReader(f, 1<<20+1))
	if len(data) > 1<<20 {
		return nil, errors.New("artifact exceeds 1 MiB")
	}
	return data, err
}
func hash(data []byte) string { return fmt.Sprintf("%x", sha256.Sum256(data)) }
