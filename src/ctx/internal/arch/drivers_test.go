package arch_test

import (
	"io/fs"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// TestLibrariesAreFoundInOnePlace keeps the search for a library of lib/ in cengine/library: a
// program reaches the engine or the ledger through its binding's Default (or names a driver with
// Select), which honours registered cgo and c2go drivers and EXT_ENGINE. A package that read
// EXT_PLEDGE_LIBRARY or EXT_LEDGER_LIBRARY itself would open purego's copy behind the program's back.
// Tests and examples may take an explicit path.
func TestLibrariesAreFoundInOnePlace(t *testing.T) {
	root := repoRoot(t)
	for _, dir := range []string{"pkg", "src"} {
		err := filepath.WalkDir(filepath.Join(root, dir), func(path string, entry fs.DirEntry, err error) error {
			if err != nil {
				return err
			}
			if entry.IsDir() {
				if name := entry.Name(); name == "node_modules" || name == "testdata" || strings.HasPrefix(name, ".") {
					return filepath.SkipDir
				}
				return nil
			}
			if filepath.Ext(path) != ".go" || strings.HasSuffix(path, "_test.go") {
				return nil
			}
			data, err := os.ReadFile(path)
			if err != nil {
				return err
			}
			for _, name := range []string{"EXT_PLEDGE_LIBRARY", "EXT_LEDGER_LIBRARY"} {
				if strings.Contains(string(data), `Getenv("`+name+`")`) {
					rel, _ := filepath.Rel(root, path)
					t.Errorf("%s reads %s; open the library through its binding's Default or Select (cengine/library.Shared)", filepath.ToSlash(rel), name)
				}
			}
			return nil
		})
		if err != nil {
			t.Fatal(err)
		}
	}
}

// TestOneGoBindingOfTheEngine keeps Go on the engine's library interface: the only Go files that
// call into C for lib/pledge are its drivers' (cgoengine/pledge/linked), and the direct binding's
// build tag does not come back.
func TestOneGoBindingOfTheEngine(t *testing.T) {
	root := repoRoot(t)
	for _, dir := range []string{"pkg", "src", "tests", "examples"} {
		err := filepath.WalkDir(filepath.Join(root, dir), func(path string, entry fs.DirEntry, err error) error {
			if err != nil {
				return err
			}
			if entry.IsDir() {
				if name := entry.Name(); name == "node_modules" || strings.HasPrefix(name, ".") {
					return filepath.SkipDir
				}
				return nil
			}
			if filepath.Ext(path) != ".go" {
				return nil
			}
			data, err := os.ReadFile(path)
			if err != nil {
				return err
			}
			text := string(data)
			rel, _ := filepath.Rel(root, path)
			rel = filepath.ToSlash(rel)
			if strings.Contains(text, "ext_cengine") && strings.HasPrefix(text, "//go:build") && strings.Contains(strings.SplitN(text, "\n", 2)[0], "ext_cengine") {
				t.Errorf("%s is built with ext_cengine; the direct cgo binding was removed: use cengine/pledge and a driver", rel)
			}
			if strings.Contains(text, "#include <"+"ext_pledge_host.h>") && !strings.HasPrefix(rel, "pkg/ext-go/cgoengine/pledge/linked/") {
				t.Errorf("%s calls lib/pledge's host ABI through cgo; only the cgo driver (cgoengine/pledge/linked) does", rel)
			}
			return nil
		})
		if err != nil {
			t.Fatal(err)
		}
	}
	if _, err := os.Stat(filepath.Join(root, "pkg/ext-go/cgoengine/pledge/ext_go_bridge.h")); err == nil {
		t.Error("pkg/ext-go/cgoengine/pledge/ext_go_bridge.h exists; the direct cgo binding was removed")
	}
}
