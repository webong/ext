// Package adaptertest installs adapters for CTN's tests: one script, sealed as an ext.adapter
// package and installed through the engine's store, trusted when asked.
package adaptertest

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"os"
	"path/filepath"
	"runtime"
	"testing"

	pledge "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/host/store"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/storelayout"
	"github.com/webong/ext/src/ctn/internal/adapter"
)

// Package is one adapter to install.
type Package struct {
	Name         string
	Capabilities []string       // the ext.adapter operations it serves
	Metadata     map[string]any // the ctx.adapter/v1 object
	Script       string         // the executable
	Trust        bool
}

// Install installs p into the store of s and returns its directory there.
func Install(t testing.TB, s *adapter.Store, p Package) string {
	t.Helper()
	source := filepath.Join(t.TempDir(), p.Name)
	if err := os.MkdirAll(source, 0o755); err != nil {
		t.Fatal(err)
	}
	executable := "ext-" + p.Name
	if err := os.WriteFile(filepath.Join(source, executable), []byte(p.Script), 0o755); err != nil {
		t.Fatal(err)
	}
	sum := sha256.Sum256([]byte(p.Script))
	digest := hex.EncodeToString(sum[:])
	operations := []map[string]string{}
	for _, op := range p.Capabilities {
		operations = append(operations, map[string]string{"name": op})
	}
	manifest := map[string]any{
		"apiVersion": "ext.io/v1", "kind": "package",
		"identity":    map[string]string{"id": p.Name, "revision": "sha256:" + digest},
		"contracts":   []any{map[string]any{"name": "ext.adapter", "version": "2.0", "operations": operations}},
		"artifacts":   []any{map[string]string{"name": "main", "path": executable, "sha256": digest, "os": runtime.GOOS, "arch": runtime.GOARCH}},
		"entrypoints": []any{map[string]any{"name": "main", "runtime": "argv", "artifact": "main", "protocols": []string{"ext.adapter/2.0"}}},
	}
	if p.Metadata != nil {
		manifest["metadata"] = map[string]any{"ctx.adapter/v1": p.Metadata}
	}
	raw, err := json.Marshal(manifest)
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(source, storelayout.ExtManifest), raw, 0o644); err != nil {
		t.Fatal(err)
	}
	packages, err := store.NewWithLayout(s.Home, store.Limits{}, storelayout.Ext())
	if err != nil {
		t.Fatal(err)
	}
	installed, err := packages.InstallWithOptions(source, store.CopyOptions{PreserveExecutableArtifacts: true})
	if err != nil {
		t.Fatal(err)
	}
	if p.Trust {
		digest, err := pledge.DirectoryDigest(installed.Directory)
		if err != nil {
			t.Fatal(err)
		}
		if err := pledge.TrustRecord(s.TrustFile, "ext.adapter/2.0", p.Name, digest); err != nil {
			t.Fatal(err)
		}
	}
	return installed.Directory
}
