package pledge

import (
	"errors"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"os"
	"path/filepath"
	"testing"
)

// The C store's whole-root reports and its layered view are held against the pure-Go store, the
// baseline. Reports change nothing, so both implementations read the same roots, which a test
// damages one way after another; at each stage they must give the same lines, in the same order,
// with the same errors.

// planter puts packages into roots through the engine store.

func TestPackageStoreReportsClosedAndMisplaced(t *testing.T) {
	s, err := OpenPackageStore(filepath.Join(t.TempDir(), "s"), PackageStoreLimits{})
	if err != nil {
		t.Fatal(err)
	}
	s.Close()
	if _, err := s.List(); !errors.Is(err, plugin.ErrClosed) {
		t.Errorf("List on a closed store: %v", err)
	}
	if _, err := s.Verify(); !errors.Is(err, plugin.ErrClosed) {
		t.Errorf("Verify on a closed store: %v", err)
	}
	if _, _, err := s.ListUnverified(); !errors.Is(err, plugin.ErrClosed) {
		t.Errorf("ListUnverified on a closed store: %v", err)
	}
	file := filepath.Join(t.TempDir(), "file")
	if err := os.WriteFile(file, []byte("x"), 0o600); err != nil {
		t.Fatal(err)
	}
	f, err := OpenPackageStore(file, PackageStoreLimits{})
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	if _, err := f.List(); err == nil {
		t.Error("List of a root that is a file succeeded")
	}
	if _, err := f.Verify(); err == nil {
		t.Error("Verify of a root that is a file succeeded")
	}
}

func TestLayeredPackageStoreRefusals(t *testing.T) {
	work := t.TempDir()
	a, b := filepath.Join(work, "a"), filepath.Join(work, "b")
	invalid := storeClass(plugin.ErrInvalid)
	cases := []struct {
		name  string
		roots []string
		want  string
	}{
		{"none", nil, invalid},
		{"empty list", []string{}, invalid},
		{"empty root", []string{a, ""}, invalid},
		{"repeated root", []string{a, b, a}, invalid},
		{"repeated by a dot", []string{a, a + string(filepath.Separator) + "."}, invalid},
		{"repeated by a slash", []string{a, a + string(filepath.Separator)}, invalid},
		{"repeated by a parent", []string{a, filepath.Join(a, "..", "a")}, invalid},
		{"fine", []string{a, b}, storeClass(nil)},
		{"fine, one root", []string{a}, storeClass(nil)},
	}
	for _, tc := range cases {
		c, err := OpenLayeredPackageStore(tc.roots, PackageStoreLimits{})
		if c != nil {
			c.Close()
		}
		if got := storeClass(err); got != tc.want {
			t.Errorf("%s: %s, want %s", tc.name, got, tc.want)
		}
	}
	if _, err := OpenLayeredPackageStore([]string{a, "x\x00y"}, PackageStoreLimits{}); !errors.Is(err, plugin.ErrInvalid) {
		t.Errorf("a root with a NUL: %v", err)
	}
	if _, err := OpenLayeredPackageStore([]string{a}, PackageStoreLimits{MaxTreeFiles: -1}); !errors.Is(err, plugin.ErrInvalid) {
		t.Errorf("a negative limit: %v", err)
	}
	c, err := OpenLayeredPackageStore([]string{a}, PackageStoreLimits{})
	if err != nil {
		t.Fatal(err)
	}
	c.Close()
	c.Close()
	if _, err := c.Load("x"); !errors.Is(err, plugin.ErrClosed) {
		t.Errorf("Load on a closed view: %v", err)
	}
	if _, err := c.List(); !errors.Is(err, plugin.ErrClosed) {
		t.Errorf("List on a closed view: %v", err)
	}
	if _, err := c.Verify(); !errors.Is(err, plugin.ErrClosed) {
		t.Errorf("Verify on a closed view: %v", err)
	}
	if _, _, err := c.ListUnverified(); !errors.Is(err, plugin.ErrClosed) {
		t.Errorf("ListUnverified on a closed view: %v", err)
	}
}
