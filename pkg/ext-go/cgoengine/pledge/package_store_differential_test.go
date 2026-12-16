package pledge

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// The C package store is held against the package store of the pure-Go engine, the baseline: the
// same operations on two roots, which must give the same outcome for each, the same installed
// manifest bytes, and the same directory below the root at the end (names, contents and, where the
// platform has them, permission bits).

// pkgSpec describes a source package. Files are written as given; the artifacts are the files
// listed by name, and Tree is a directory artifact.
type pkgSpec struct {
	id, revision, contract string
	files                  []pkgFile // file artifacts, named by their position
	tree                   []pkgFile // the files of the tree artifact "data"
	entrypoint             int       // 1-based index of the file artifact that is an entrypoint, 0 for none
	indent                 string    // how plugin.json is written: "" compact, otherwise the indent
	extra                  map[string]string
}
type pkgFile struct {
	path, body string
	exec       bool
}

func writeStoreSource(t *testing.T, root string, spec pkgSpec) string {
	t.Helper()
	if spec.contract == "" {
		spec.contract = "example.read"
	}
	dir := filepath.Join(root, strings.ReplaceAll(spec.id, "/", "_")+"-"+spec.revision)
	put := func(rel, body string, exec bool) {
		p := filepath.Join(dir, filepath.FromSlash(rel))
		if err := os.MkdirAll(filepath.Dir(p), 0o700); err != nil {
			t.Fatal(err)
		}
		mode := os.FileMode(0o600)
		if exec {
			mode = 0o700
		}
		if err := os.WriteFile(p, []byte(body), mode); err != nil {
			t.Fatal(err)
		}
		if err := os.Chmod(p, mode); err != nil {
			t.Fatal(err)
		}
	}
	m := packagekit.Manifest{APIVersion: packagekit.Version,
		Descriptor: plugin.Descriptor{APIVersion: plugin.APIVersion, Identity: plugin.Identity{ID: spec.id, Revision: spec.revision},
			Contracts: []plugin.Contract{{ContractRef: plugin.ContractRef{Name: spec.contract, Version: "v1"}, Operations: []plugin.Operation{{Name: "read"}}}}}}
	for i, f := range spec.files {
		put(f.path, f.body, f.exec)
		sum := sha256.Sum256([]byte(f.body))
		m.Artifacts = append(m.Artifacts, packagekit.Artifact{Name: fmt.Sprintf("a%d", i+1), Path: f.path, SHA256: hex.EncodeToString(sum[:])})
	}
	if len(spec.tree) > 0 {
		for _, f := range spec.tree {
			put("data/"+f.path, f.body, f.exec)
		}
		digest, err := plugin.DirectoryDigest(filepath.Join(dir, "data"))
		if err != nil {
			t.Fatal(err)
		}
		m.Artifacts = append(m.Artifacts, packagekit.Artifact{Name: "data", Path: "data", SHA256: digest, Kind: packagekit.ArtifactTree})
	}
	if spec.entrypoint > 0 {
		m.Entrypoints = []packagekit.Entrypoint{{Name: "default", Runtime: "jsonline", Artifact: fmt.Sprintf("a%d", spec.entrypoint), Protocols: []string{plugin.APIVersion}}}
	}
	for rel, body := range spec.extra {
		put(rel, body, false)
	}
	var raw []byte
	var err error
	if spec.indent == "" {
		raw, err = json.Marshal(m)
	} else {
		raw, err = json.MarshalIndent(m, "", spec.indent)
		raw = append(raw, "\r\n\r\n"...) // not what the Go store would write
	}
	if err != nil {
		t.Fatal(err)
	}
	put("plugin.json", string(raw), false)
	return dir
}

func storeClass(err error) string {
	switch {
	case err == nil:
		return "ok"
	case errors.Is(err, ErrPackageExists):
		return "exists"
	case errors.Is(err, plugin.ErrNotFound):
		return "not found"
	case errors.Is(err, plugin.ErrMismatch):
		return "mismatch"
	case errors.Is(err, plugin.ErrInvalid):
		return "invalid"
	}
	return "other"
}

// snapshot lists everything below root: kind, permission bits and content digest.

// run is what a scenario sees: the store, a place to build sources, and a transcript.

// A closed store refuses every call; a store whose root is a file is not a store.
func TestPackageStoreClosedAndMisplaced(t *testing.T) {
	s, err := OpenPackageStore(filepath.Join(t.TempDir(), "s"), PackageStoreLimits{})
	if err != nil {
		t.Fatal(err)
	}
	s.Close()
	s.Close()
	if _, err := s.IDs(); !errors.Is(err, plugin.ErrClosed) {
		t.Fatal(err)
	}
	if _, err := s.Install("x", false); !errors.Is(err, plugin.ErrClosed) {
		t.Fatal(err)
	}
	if err := s.Remove("x"); !errors.Is(err, plugin.ErrClosed) {
		t.Fatal(err)
	}
	for _, bad := range []struct {
		root   string
		limits PackageStoreLimits
	}{{"", PackageStoreLimits{}}, {"x\x00y", PackageStoreLimits{}}, {"r", PackageStoreLimits{MaxArtifactBytes: -1}}, {"r", PackageStoreLimits{MaxTreeFiles: -1}}, {"r", PackageStoreLimits{MaxTreeBytes: -1}}} {
		if _, err := OpenPackageStore(bad.root, bad.limits); !errors.Is(err, plugin.ErrInvalid) {
			t.Errorf("OpenPackageStore(%q, %+v) = %v, want ErrInvalid", bad.root, bad.limits, err)
		}
	}
	file := filepath.Join(t.TempDir(), "file")
	if err := os.WriteFile(file, []byte("x"), 0o600); err != nil {
		t.Fatal(err)
	}
	s, err = OpenPackageStore(file, PackageStoreLimits{})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	if _, err := s.IDs(); !errors.Is(err, plugin.ErrInvalid) {
		t.Errorf("IDs on a file root: %v", err)
	}
	if _, err := s.Install(writeStoreSource(t, t.TempDir(), pkgSpec{id: "example/a", revision: "r1", files: []pkgFile{{path: "f", body: "a"}}}), false); !errors.Is(err, plugin.ErrInvalid) && storeClass(err) == "ok" {
		t.Errorf("Install into a file root: %v", err)
	}
}
