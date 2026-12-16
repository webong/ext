package host_test

import (
	"encoding/json"
	"os"
	"path/filepath"
	"runtime"
	"testing"

	native "github.com/webong/ext/pkg/ext-go/cengine/pledge"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

// executableManifest and sourceManifest have the engine seal a package, as
// cgoengine/pledge/packages does (this module cannot import it).
func executableManifest(t testing.TB, id, version string, contracts []plugin.Contract, executable string) packagekit.Manifest {
	t.Helper()
	m := packagekit.Manifest{
		APIVersion:  packagekit.Version,
		Descriptor:  plugin.Descriptor{APIVersion: plugin.APIVersion, Identity: plugin.Identity{ID: id, Version: version}, Contracts: contracts},
		Artifacts:   []packagekit.Artifact{{Name: "executable", Path: filepath.Base(executable)}},
		Entrypoints: []packagekit.Entrypoint{{Name: "main", Runtime: packagekit.ExecutableRuntime, Artifact: "executable", Protocols: []string{plugin.APIVersion}}},
	}
	return seal(t, m, filepath.Dir(executable), runtime.GOOS, runtime.GOARCH)
}

func sourceManifest(t testing.TB, id, version string, contracts []plugin.Contract, root string, files []string) packagekit.Manifest {
	t.Helper()
	m := packagekit.Manifest{
		APIVersion: packagekit.Version,
		Descriptor: plugin.Descriptor{APIVersion: plugin.APIVersion, Identity: plugin.Identity{ID: id, Version: version}, Contracts: contracts},
	}
	for _, file := range files {
		info, err := os.Lstat(filepath.Join(root, filepath.FromSlash(file)))
		if err != nil {
			t.Fatal(err)
		}
		a := packagekit.Artifact{Name: file, Path: file}
		if info.IsDir() {
			a.Kind = packagekit.ArtifactTree
		}
		m.Artifacts = append(m.Artifacts, a)
	}
	return seal(t, m, root, "", "")
}

func seal(t testing.TB, m packagekit.Manifest, root, goos, goarch string) packagekit.Manifest {
	t.Helper()
	lib, err := native.Default()
	if err != nil {
		t.Skipf("C engine unavailable: %v", err)
	}
	template, err := json.Marshal(m)
	if err != nil {
		t.Fatal(err)
	}
	var sealed json.RawMessage
	if err := lib.Objects().Library().Call("package_seal", map[string]any{"manifest": json.RawMessage(template), "root": root, "os": goos, "arch": goarch}, &sealed); err != nil {
		t.Fatal(err)
	}
	out, err := packagekit.Decode(sealed)
	if err != nil {
		t.Fatal(err)
	}
	return out
}
