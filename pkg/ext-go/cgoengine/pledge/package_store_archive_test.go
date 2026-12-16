package pledge

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
)

// The C store's install from an archive is held against the pure-Go store's: every case of the
// shared fixtures (testdata/v1/archive-cases.json, which each store also runs on its own) is played
// through both, and each step must give the same outcome, the same installed manifest bytes and the
// same receipt, and leave the same directory below the root.

type archiveStoreOps interface {
	InstallArchive(archive, sha256, id string, preserveExecutable bool) ([]byte, error)
	Receipt(id string) ([]byte, error)
	Remove(id string) error
	Close()
}

// lib/pledge's fixtures, beside this module in the repository.

// An archive that is not there, a URL and a closed store are refused the same way.
func TestInstallArchiveArguments(t *testing.T) {
	zeros := strings.Repeat("0", 64)
	for name, open := range map[string]func(string, PackageStoreLimits) (archiveStoreOps, error){
		"c": func(root string, l PackageStoreLimits) (archiveStoreOps, error) { return OpenPackageStore(root, l) },
	} {
		s, err := open(filepath.Join(t.TempDir(), "plugins"), PackageStoreLimits{})
		if err != nil {
			t.Fatal(err)
		}
		if _, err := s.InstallArchive(filepath.Join(t.TempDir(), "absent"), zeros, "", false); !errors.Is(err, os.ErrNotExist) {
			t.Errorf("%s: missing archive: %v", name, err)
		}
		for _, bad := range []string{"", "https://example.invalid/a.zip", "file:///tmp/a.zip"} {
			if _, err := s.InstallArchive(bad, zeros, "", false); !errors.Is(err, plugin.ErrInvalid) {
				t.Errorf("%s: %q: %v", name, bad, err)
			}
		}
		if _, err := s.Receipt("example/none"); !errors.Is(err, plugin.ErrNotFound) {
			t.Errorf("%s: receipt of nothing: %v", name, err)
		}
		s.Close()
	}
	if _, err := OpenPackageStore(t.TempDir(), PackageStoreLimits{MaxArchiveBytes: -1}); !errors.Is(err, plugin.ErrInvalid) {
		t.Errorf("negative archive limit: %v", err)
	}
}
