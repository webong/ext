package pledge

import (
	"errors"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"path/filepath"
	"testing"
)

// ResolveEntrypoint in the C store is held against the pure-Go store's, the baseline. Both roots are
// given the same packages, and every case asks both for the same entrypoint: the selection, the
// digest and the path below the root must agree, and so must the class of every refusal. The
// platform is the machine's own (runtime.GOOS and runtime.GOARCH), so artifacts and entrypoints are
// written relative to it and the cases hold on every platform.

// otherOS is an operating system that entryMatchesOS knows and this machine is not.

// resolveSource writes a package at dir: a file artifact bin/<name> per artifact and the entrypoints.

// an entrypoint named for this operating system beats the plain one; one named for another is skipped

// 3 for os and arch, 2 for os alone, 1 for arch alone; wrong platforms and other runtimes and protocols never count

// two entrypoints at the same score: the first in manifest order

// nothing here can run on this platform

// no entrypoint at all

// the selections the rules are meant to give, not just agreement

// a package changed behind the store's back is read first, so it is never selected

func TestResolveEntrypointRefusesAClosedStoreAndNulBytes(t *testing.T) {
	c, err := OpenPackageStore(filepath.Join(t.TempDir(), "store"), PackageStoreLimits{})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := c.ResolveEntrypoint("a\x00b", "example", "v1", "p/v1", "x"); !errors.Is(err, plugin.ErrInvalid) {
		t.Errorf("a NUL in the id: %v", err)
	}
	if _, err := c.ResolveEntrypoint("a", "example", "v1", "p\x00", "x"); !errors.Is(err, plugin.ErrInvalid) {
		t.Errorf("a NUL in the protocol: %v", err)
	}
	c.Close()
	if _, err := c.ResolveEntrypoint("a", "example", "v1", "p/v1", "x"); !errors.Is(err, plugin.ErrClosed) {
		t.Errorf("a closed store: %v", err)
	}
}
