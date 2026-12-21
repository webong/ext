package pledge_test

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge/trust"
	cgo "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

// The digest of an installed package is stable, and an unlisted file fails it.
func TestInstalledStoreDigest(t *testing.T) {
	root := filepath.Join(t.TempDir(), "store")
	source := t.TempDir()
	body := []byte("one")
	if err := os.WriteFile(filepath.Join(source, "main"), body, 0o600); err != nil {
		t.Fatal(err)
	}
	sum := sha256.Sum256(body)
	manifest := packagekit.Manifest{
		APIVersion: packagekit.Version,
		Descriptor: plugin.Descriptor{APIVersion: plugin.APIVersion,
			Identity:  plugin.Identity{ID: "example/a", Revision: "r1"},
			Contracts: []plugin.Contract{{ContractRef: plugin.ContractRef{Name: "example.read", Version: "v1"}, Operations: []plugin.Operation{{Name: "read"}}}}},
		Artifacts: []packagekit.Artifact{{Name: "main", Path: "main", SHA256: hex.EncodeToString(sum[:])}},
	}
	raw, err := json.Marshal(manifest)
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(source, "plugin.json"), raw, 0o600); err != nil {
		t.Fatal(err)
	}
	c, err := cgo.OpenPackageStore(root, cgo.PackageStoreLimits{})
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	if _, err := c.Install(source, false); err != nil {
		t.Fatal(err)
	}
	want, err := cgo.StoreDigest(root, "example/a")
	if err != nil || len(want) != 64 {
		t.Fatalf("digest = %q, %v", want, err)
	}
	got, err := cgo.StoreDigest(root, "example/a")
	if err != nil || got != want {
		t.Fatalf("second digest = %q, %v; want %q", got, err, want)
	}
	if err := os.WriteFile(filepath.Join(root, "example%2fa", "extra"), []byte("x"), 0o600); err != nil {
		t.Fatal(err)
	}
	_, err = cgo.StoreDigest(root, "example/a")
	if !errors.Is(err, plugin.ErrInvalid) {
		t.Fatalf("unlisted file accepted: %v", err)
	}
}

// Trust records are scoped: a record in one scope says nothing about another, a
// changed digest is Changed, and revoking one scope keeps the others.
func TestScopedTrust(t *testing.T) {
	path := filepath.Join(t.TempDir(), "trust.json")
	first := sha256.Sum256([]byte("first"))
	second := sha256.Sum256([]byte("second"))
	a, b := hex.EncodeToString(first[:]), hex.EncodeToString(second[:])
	check := func(stage, scope, digest string, want trust.State) {
		t.Helper()
		got, err := cgo.TrustStateOf(path, scope, "example/a", digest)
		if err != nil || got != want {
			t.Fatalf("%s: %s = %v, %v; want %v", stage, scope, got, err, want)
		}
	}
	check("initial", "ext.command/v1", a, trust.Untrusted)
	if err := cgo.TrustRecord(path, "ext.command/v1", "example/a", a); err != nil {
		t.Fatal(err)
	}
	check("recorded", "ext.command/v1", a, trust.Trusted)
	check("changed digest", "ext.command/v1", b, trust.Changed)
	check("other scope", "inference.provider/v1", b, trust.Untrusted)
	if err := cgo.TrustRecord(path, "inference.provider/v1", "example/a", b); err != nil {
		t.Fatal(err)
	}
	if err := cgo.TrustRevoke(path, "ext.command/v1", "example/a"); err != nil {
		t.Fatal(err)
	}
	check("revoked", "ext.command/v1", a, trust.Untrusted)
	check("other scope kept", "inference.provider/v1", b, trust.Trusted)
}
