package arch_test

import (
	"go/parser"
	"go/token"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
)

// Backend root packages consume the shared contracts in engine/plugin and
// engine/plugin/interop. Any other engine import is an explicit implementation
// or the published installed-package convenience API.
func TestBackendLibrariesUseSharedContracts(t *testing.T) {
	contracts := map[string]bool{pluginPrefix + "/engine/plugin": true, pluginPrefix + "/engine/plugin/interop": true}
	allowed := map[string]map[string]bool{
		"yaegi/package.go": {pluginPrefix + "/engine/plugin/host/store": true, pluginPrefix + "/engine/plugin/package": true},
		"yaegi/yaegi.go":   {pluginPrefix + "/engine/plugin/transport/inprocess": true},
		"wasm/wasm.go":     {pluginPrefix + "/engine/plugin/transport/jsonline": true},
	}
	for _, backend := range []string{"yaegi", "wasm", "hashicorp"} {
		dir := filepath.Join(repoRoot(t), "pkg/ext-go", backend)
		entries, err := os.ReadDir(dir)
		if err != nil {
			t.Fatal(err)
		}
		for _, entry := range entries {
			if entry.IsDir() || !strings.HasSuffix(entry.Name(), ".go") || strings.HasSuffix(entry.Name(), "_test.go") {
				continue
			}
			file, err := parser.ParseFile(token.NewFileSet(), filepath.Join(dir, entry.Name()), nil, parser.ImportsOnly)
			if err != nil {
				t.Fatal(err)
			}
			for _, imp := range file.Imports {
				name, _ := strconv.Unquote(imp.Path.Value)
				if strings.HasPrefix(name, pluginPrefix+"/engine/") && !contracts[name] && !allowed[backend+"/"+entry.Name()][name] {
					t.Errorf("%s/%s imports implementation %s for a shared contract", backend, entry.Name(), name)
				}
			}
		}
	}
}
