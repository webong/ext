package store

import (
	"encoding/json"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"

	cgoengine "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

// ExecutablePackage describes a compiled guest to seal as an ext.io/v1 package.
type ExecutablePackage struct {
	Descriptor plugin.Descriptor
	Protocol   string
	Binary     string
	OutputDir  string
	// ManifestPath defaults to ManifestName for existing library callers.
	ManifestPath string
	OS           string
	Arch         string
}

// SealExecutable copies a compiled guest into the new directory OutputDir as
// provider (provider.exe on Windows) and has the engine seal it (lib/pledge's
// package_seal), as ext package pack --descriptor does: one argv entrypoint
// speaking Protocol, which the descriptor must declare, with the executable's
// digest as the revision. Nothing is installed or trusted, and no product is
// selected.
func SealExecutable(options ExecutablePackage) (packagekit.Manifest, error) {
	if options.Binary == "" || options.OutputDir == "" || options.Protocol == "" {
		return packagekit.Manifest{}, plugin.ErrInvalid
	}
	declared := false
	for _, contract := range options.Descriptor.Contracts {
		declared = declared || contract.Name+"/"+contract.Version == options.Protocol
	}
	if !declared {
		return packagekit.Manifest{}, plugin.ErrInvalid
	}
	info, err := os.Lstat(options.Binary)
	if err != nil {
		return packagekit.Manifest{}, err
	}
	if !info.Mode().IsRegular() {
		return packagekit.Manifest{}, plugin.ErrInvalid
	}
	if options.OS == "" {
		options.OS = runtime.GOOS
	}
	if options.Arch == "" {
		options.Arch = runtime.GOARCH
	}
	manifestPath := options.ManifestPath
	if manifestPath == "" {
		manifestPath = ManifestName
	}
	if _, err := os.Lstat(options.OutputDir); err == nil {
		return packagekit.Manifest{}, fmt.Errorf("%w: output directory exists", plugin.ErrInvalid)
	} else if !os.IsNotExist(err) {
		return packagekit.Manifest{}, err
	}
	parent := filepath.Dir(options.OutputDir)
	if err := os.MkdirAll(parent, 0o700); err != nil {
		return packagekit.Manifest{}, err
	}
	staging, err := os.MkdirTemp(parent, ".ext-package-")
	if err != nil {
		return packagekit.Manifest{}, err
	}
	defer os.RemoveAll(staging)
	name := "provider"
	if options.OS == "windows" {
		name += ".exe"
	}
	if err := copyExecutable(options.Binary, info, filepath.Join(staging, name)); err != nil {
		return packagekit.Manifest{}, err
	}
	descriptor := options.Descriptor
	descriptor.Identity.Revision = ""
	template, err := json.Marshal(packagekit.Manifest{
		APIVersion:  packagekit.Version,
		Descriptor:  descriptor,
		Artifacts:   []packagekit.Artifact{{Name: "main", Path: name, OS: options.OS, Arch: options.Arch}},
		Entrypoints: []packagekit.Entrypoint{{Name: "main", Runtime: "argv", Artifact: "main", Protocols: []string{options.Protocol}}},
	})
	if err != nil {
		return packagekit.Manifest{}, err
	}
	sealed, err := cgoengine.SealPackage(cgoengine.SealOptions{Manifest: template, Root: staging, ManifestPath: manifestPath, OS: options.OS, Arch: options.Arch})
	if err != nil {
		return packagekit.Manifest{}, err
	}
	manifest, err := packagekit.Decode(sealed)
	if err != nil {
		return packagekit.Manifest{}, err
	}
	if err := WriteManifestAt(staging, manifestPath, manifest); err != nil {
		return packagekit.Manifest{}, err
	}
	if err := os.Rename(staging, options.OutputDir); err != nil {
		return packagekit.Manifest{}, err
	}
	return manifest, nil
}

// copyExecutable copies the file the caller named, refusing one that changed
// since it was checked or that exceeds DefaultMaxArtifactBytes.
func copyExecutable(source string, checked os.FileInfo, target string) error {
	input, err := os.Open(source)
	if err != nil {
		return err
	}
	defer input.Close()
	opened, err := input.Stat()
	if err != nil || !os.SameFile(checked, opened) {
		return plugin.ErrInvalid
	}
	output, err := os.OpenFile(target, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o700)
	if err != nil {
		return err
	}
	n, copyErr := io.Copy(output, io.LimitReader(input, DefaultMaxArtifactBytes+1))
	if err := output.Close(); copyErr == nil {
		copyErr = err
	}
	if copyErr != nil {
		return copyErr
	}
	if n > DefaultMaxArtifactBytes {
		return plugin.ErrInvalid
	}
	return nil
}
