package packages

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"sort"

	cgoengine "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

// ExecutableManifest seals a one-executable package for the running GOOS and
// GOARCH. The executable sits beside the manifest under its base name. The
// entrypoint "main" runs under the process runtime and speaks plugin.APIVersion
// over JSON lines. Sealing is the engine's (package_seal): the artifact's digest
// is the revision, so any rebuild is a new immutable revision.
func ExecutableManifest(id, version string, contracts []plugin.Contract, executable string) (packagekit.Manifest, error) {
	info, err := os.Lstat(executable)
	if err != nil {
		return packagekit.Manifest{}, err
	}
	if !info.Mode().IsRegular() {
		return packagekit.Manifest{}, fmt.Errorf("%w: %s is not a regular file", plugin.ErrInvalid, filepath.Base(executable))
	}
	m := packagekit.Manifest{
		APIVersion: packagekit.Version,
		Descriptor: plugin.Descriptor{
			APIVersion: plugin.APIVersion,
			Identity:   plugin.Identity{ID: id, Version: version},
			Contracts:  contracts,
		},
		Artifacts:   []packagekit.Artifact{{Name: "executable", Path: filepath.Base(executable)}},
		Entrypoints: []packagekit.Entrypoint{{Name: "main", Runtime: packagekit.ExecutableRuntime, Artifact: "executable", Protocols: []string{plugin.APIVersion}}},
	}
	return seal(m, filepath.Dir(executable), runtime.GOOS, runtime.GOARCH)
}

// SourceManifest seals a portable package of source files and directories that
// the consumer runs under a runtime it owns; it declares no entrypoint. files are
// slash-separated paths relative to root, each listed once as an artifact whose
// name is its path. A directory becomes one tree artifact (see
// cgoengine.TreeDigest), which suits large vendored dependency trees. The
// revision is the digest of the canonical manifest, so it follows content and
// names, not the order given.
func SourceManifest(id, version string, contracts []plugin.Contract, root string, files []string) (packagekit.Manifest, error) {
	if len(files) == 0 {
		return packagekit.Manifest{}, fmt.Errorf("%w: a source package needs at least one file", plugin.ErrInvalid)
	}
	sorted := append([]string(nil), files...)
	sort.Strings(sorted)
	artifacts := make([]packagekit.Artifact, 0, len(sorted))
	for i, file := range sorted {
		if i > 0 && file == sorted[i-1] {
			return packagekit.Manifest{}, fmt.Errorf("%w: file %q is listed twice", plugin.ErrInvalid, file)
		}
		if !plugin.PortablePath(file) {
			return packagekit.Manifest{}, fmt.Errorf("%w: file path %q is not portable", plugin.ErrInvalid, file)
		}
		info, err := os.Lstat(filepath.Join(root, filepath.FromSlash(file)))
		if err != nil {
			return packagekit.Manifest{}, err
		}
		a := packagekit.Artifact{Name: file, Path: file}
		if info.IsDir() {
			a.Kind = packagekit.ArtifactTree
		}
		artifacts = append(artifacts, a)
	}
	m := packagekit.Manifest{
		APIVersion: packagekit.Version,
		Descriptor: plugin.Descriptor{
			APIVersion: plugin.APIVersion,
			Identity:   plugin.Identity{ID: id, Version: version},
			Contracts:  contracts,
		},
		Artifacts: artifacts,
	}
	return seal(m, root, "", "")
}

// seal has the engine seal the template m against the artifacts under root, for
// one target or, with none, as a portable package.
func seal(m packagekit.Manifest, root, goos, goarch string) (packagekit.Manifest, error) {
	template, err := json.Marshal(m)
	if err != nil {
		return packagekit.Manifest{}, err
	}
	sealed, err := cgoengine.SealPackage(cgoengine.SealOptions{Manifest: template, Root: root, OS: goos, Arch: goarch})
	if err != nil {
		return packagekit.Manifest{}, err
	}
	return packagekit.Decode(sealed)
}
