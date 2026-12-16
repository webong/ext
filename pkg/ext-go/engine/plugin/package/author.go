package packagekit

import (
	"errors"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"io"
	"os"
)

// ExecutableRuntime is the entrypoint runtime that runs an executable artifact;
// the process backend's Profile uses the same name. Sealing a package (its
// digests, revision and target) is the engine's: see cgoengine/pledge/packages.
const ExecutableRuntime = "process"

// Name is the package identity ID.
func (m Manifest) Name() string { return m.Descriptor.Identity.ID }

// Version is the package release version, which may be empty.
func (m Manifest) Version() string { return m.Descriptor.Identity.Version }

// Supports reports whether the package serves an exact contract version.
func (m Manifest) Supports(name, version string) bool {
	for _, c := range m.Descriptor.Contracts {
		if c.Name == name && c.Version == version {
			return true
		}
	}
	return false
}

// WithReverse returns the manifest declaring the host operations its plugin may
// call (see plugin.Descriptor.Reverse). Declaring progress needs no helper: set
// Operation.Progress in the contracts. A manifest generator writes both as the descriptor's
// "reverse" list and each operation's "progress" flag.
func (m Manifest) WithReverse(reverse []plugin.Contract) (Manifest, error) {
	m.Descriptor.Reverse = cloneContracts(reverse)
	return m, m.Validate()
}

func cloneContracts(contracts []plugin.Contract) []plugin.Contract {
	return plugin.Descriptor{Contracts: contracts}.Clone().Contracts
}

// LoadDescriptor reads a descriptor from a package manifest (ext.io/v1) or
// from a file holding just a descriptor, bounded by plugin.MaxFrameBytes.
func LoadDescriptor(path string) (plugin.Descriptor, error) {
	data, err := readBounded(path)
	if err != nil {
		return plugin.Descriptor{}, err
	}
	if m, err := Decode(data); err == nil {
		return m.Descriptor.Clone(), nil
	}
	var d plugin.Descriptor
	if err := plugin.Decode(data, &d); err != nil {
		return plugin.Descriptor{}, err
	}
	return d, d.Validate()
}

func readBounded(path string) ([]byte, error) {
	file, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer file.Close()
	data, err := io.ReadAll(io.LimitReader(file, plugin.MaxFrameBytes+1))
	if err != nil {
		return nil, err
	}
	if len(data) > plugin.MaxFrameBytes {
		return nil, errors.New("file exceeds the plugin frame limit")
	}
	return data, nil
}
