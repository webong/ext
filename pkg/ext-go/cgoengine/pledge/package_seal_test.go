package pledge

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"testing"

	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

func TestSealPackage(t *testing.T) {
	root := t.TempDir()
	if err := os.WriteFile(filepath.Join(root, "run"), []byte("#!/bin/sh\n"), 0o700); err != nil {
		t.Fatal(err)
	}
	template := json.RawMessage(`{"apiVersion":"ext.io/v1","kind":"package",
		"identity":{"id":"example","revision":""},
		"contracts":[{"name":"example","version":"v1","operations":[{"name":"run"}]}],
		"artifacts":[{"name":"run","path":"run"},{"name":"win","path":"run.exe","os":"windows"}],
		"entrypoints":[{"name":"main","runtime":"argv","artifact":"run","protocols":["example/1"]}]}`)
	sealed, err := SealPackage(SealOptions{Manifest: template, Root: root, OS: "linux", Arch: "arm64"})
	if err != nil {
		if errors.Is(err, ErrUnsupported) {
			t.Skip(err)
		}
		t.Fatal(err)
	}
	var m packagekit.Manifest
	if err := json.Unmarshal(sealed, &m); err != nil {
		t.Fatal(err)
	}
	sum := sha256.Sum256([]byte("#!/bin/sh\n"))
	digest := hex.EncodeToString(sum[:])
	if len(m.Artifacts) != 1 || m.Artifacts[0].SHA256 != digest || m.Artifacts[0].OS != "linux" || m.Artifacts[0].Arch != "arm64" {
		t.Fatalf("artifacts %+v", m.Artifacts)
	}
	if m.Descriptor.Identity.Revision != digest {
		t.Fatalf("revision %q, want the launcher's digest", m.Descriptor.Identity.Revision)
	}
	if err := m.Validate(); err != nil {
		t.Fatal(err)
	}
	wrong := json.RawMessage(`{"apiVersion":"ext.io/v1","kind":"package","identity":{"id":"example","revision":""},
		"contracts":[{"name":"example","version":"v1","operations":[{"name":"run"}]}],
		"artifacts":[{"name":"run","path":"run","sha256":"` + hex.EncodeToString(make([]byte, 32)) + `"}]}`)
	if _, err := SealPackage(SealOptions{Manifest: wrong, Root: root, OS: "linux", Arch: "arm64"}); !errors.Is(err, ErrMismatch) {
		t.Fatalf("a wrong digest: %v", err)
	}
}
