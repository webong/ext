package adapter

import (
	"os"
	"path/filepath"
	"testing"
)

func TestTrustIgnoresOldAdapterGrants(t *testing.T) {
	home := t.TempDir()
	loaded, err := LoadDirectory(fixtureAdapter(t, t.TempDir(), "example", "computer"))
	if err != nil {
		t.Fatal(err)
	}
	digest, err := loaded.Checksum()
	if err != nil {
		t.Fatal(err)
	}
	data := []byte("example " + digest + "\n")
	path := filepath.Join(home, "trust")
	if err := os.WriteFile(path, data, 0600); err != nil {
		t.Fatal(err)
	}
	if state, err := NewStore(home).TrustState(loaded); err != nil || state != TrustUntrusted {
		t.Fatalf("old adapter grants were imported: %s %v", state, err)
	}
	after, err := os.ReadFile(path)
	if err != nil || string(after) != string(data) {
		t.Fatalf("old data changed: %s, %v", after, err)
	}
}
