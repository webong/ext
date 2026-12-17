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
