package app

import (
	"os"
	"path/filepath"
	"runtime"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge/host/store"
	ginference "github.com/webong/ext/src/ctn/inference"
)

func TestSealProviderInstallsAndResolves(t *testing.T) {
	root := t.TempDir()
	binary := filepath.Join(root, "guest")
	if err := os.WriteFile(binary, []byte("guest executable"), 0o700); err != nil {
		t.Fatal(err)
	}
	packageDir := filepath.Join(root, "package")
	manifest, err := sealProvider(ginference.Descriptor(ginference.Identity{ID: "sample", Version: "1.0.0"}), ginference.Protocol, binary, packageDir, "", "")
	if err != nil {
		t.Fatal(err)
	}
	s, err := store.New(filepath.Join(root, "installed"), store.Limits{})
	if err != nil {
		t.Fatal(err)
	}
	installed, err := s.Install(packageDir)
	if err != nil {
		t.Fatal(err)
	}
	digest, err := installed.Digest()
	if err != nil {
		t.Fatal(err)
	}
	selected, err := s.ResolveEntrypoint("sample", ginference.ContractName, ginference.ContractVersion, "ext.intelligence.inference/v1", digest)
	if err != nil {
		t.Fatal(err)
	}
	if selected.Path == "" || selected.Package.Version() != manifest.Version() {
		t.Fatalf("wrong selection: %+v", selected)
	}
	if _, err := sealProvider(ginference.Descriptor(ginference.Identity{ID: "sample", Version: "1.0.0"}), ginference.Protocol, binary, packageDir, "", ""); err == nil {
		t.Fatal("overwrote existing package")
	}
}

func TestSealProviderCrossTarget(t *testing.T) {
	root := t.TempDir()
	binary := filepath.Join(root, "guest")
	if err := os.WriteFile(binary, []byte("cross target"), 0o700); err != nil {
		t.Fatal(err)
	}
	manifest, err := sealProvider(ginference.Descriptor(ginference.Identity{ID: "cross", Version: "1"}), ginference.Protocol, binary, filepath.Join(root, "package"), "windows", "amd64")
	if err != nil {
		t.Fatal(err)
	}
	if manifest.Artifacts[0].OS != "windows" || manifest.Artifacts[0].Arch != "amd64" || manifest.Artifacts[0].Path != "provider.exe" {
		t.Fatalf("wrong target artifact: %+v", manifest.Artifacts[0])
	}
	if runtime.GOOS != "windows" {
		s, err := store.New(filepath.Join(root, "installed"), store.Limits{})
		if err != nil {
			t.Fatal(err)
		}
		installed, err := s.Install(filepath.Join(root, "package"))
		if err != nil {
			t.Fatal(err)
		}
		digest, err := installed.Digest()
		if err != nil {
			t.Fatal(err)
		}
		if _, err := s.ResolveEntrypoint("cross", ginference.ContractName, ginference.ContractVersion, "ext.intelligence.inference/v1", digest); err == nil {
			t.Fatal("cross-target executable selected on wrong OS")
		}
	}
}
