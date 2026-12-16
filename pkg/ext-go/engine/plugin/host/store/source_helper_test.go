package store_test

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"
	"testing"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

// sourceManifest describes a portable source package of files under root (a
// directory is one tree artifact), with the digests of the Go reference. Sealing
// for real is the engine's (cgoengine/pledge/packages.SourceManifest); this store
// is the conformance reference and builds what it checks itself.
func sourceManifest(tb testing.TB, id string, root string, files []string) packagekit.Manifest {
	tb.Helper()
	m := packagekit.Manifest{
		APIVersion: packagekit.Version,
		Descriptor: plugin.Descriptor{APIVersion: plugin.APIVersion, Identity: plugin.Identity{ID: id, Version: "1.0.0"}, Contracts: treeContracts},
	}
	revision := sha256.New() // follows content, as a sealed revision does
	for _, file := range files {
		info, err := os.Lstat(filepath.Join(root, filepath.FromSlash(file)))
		if err != nil {
			tb.Fatal(err)
		}
		digest, err := plugin.ArtifactDigest(root, file, info.IsDir())
		if err != nil {
			tb.Fatal(err)
		}
		a := packagekit.Artifact{Name: file, Path: file, SHA256: digest}
		if info.IsDir() {
			a.Kind = packagekit.ArtifactTree
		}
		m.Artifacts = append(m.Artifacts, a)
		fmt.Fprintf(revision, "%s %s\n", file, digest)
	}
	m.Descriptor.Identity.Revision = hex.EncodeToString(revision.Sum(nil))
	if err := m.Validate(); err != nil {
		tb.Fatal(err)
	}
	return m
}
