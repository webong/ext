package packages

import (
	"encoding/json"

	pledge "github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

// ValidateManifest reports whether m is a valid ext.io/v1 manifest.
func ValidateManifest(m packagekit.Manifest) error {
	return pledge.EngineValue("package.validate", m, nil)
}

// ResolvePackages orders manifests provider-before-consumer, requiring unique
// exact providers and rejecting cycles. It neither executes nor grants access.
func ResolvePackages(manifests []packagekit.Manifest) (packagekit.Plan, error) {
	if manifests == nil {
		manifests = []packagekit.Manifest{}
	}
	var out packagekit.Plan
	err := pledge.EngineValue("package.resolve", manifests, &out)
	return out, err
}

// ResolvePackagesFor resolves requirements for an explicit operating system and architecture.
func ResolvePackagesFor(manifests []packagekit.Manifest, os, arch string) (packagekit.Plan, error) {
	if manifests == nil {
		manifests = []packagekit.Manifest{}
	}
	var out packagekit.Plan
	err := pledge.EngineValue("package.resolve_for", map[string]any{"packages": manifests, "os": os, "arch": arch}, &out)
	return out, err
}

// SelectEntrypoint chooses the named entrypoint for the environment.
func SelectEntrypoint(m packagekit.Manifest, name string, env packagekit.Environment) (packagekit.LaunchSelection, error) {
	var out packagekit.LaunchSelection
	err := pledge.EngineValue("package.select", map[string]any{"manifest": m, "name": name, "environment": map[string]any{"os": env.OS, "arch": env.Arch, "runtimes": env.Runtimes, "sharedVersions": env.SharedVersions}}, &out)
	return out, err
}

// VerifyArtifacts checks the manifest and the files it lists under root, in C.
// The application must protect reviewed files against modification and
// separately establish trust.
func VerifyArtifacts(m packagekit.Manifest, root string) error {
	data, err := json.Marshal(m)
	if err != nil {
		return err
	}
	return pledge.VerifyPackage(data, root)
}
