package pledge

import (
	"encoding/json"

	native "github.com/webong/ext/pkg/ext-go/cengine/pledge"
)

// SealOptions names a package template and the one target it is sealed for (see
// cengine/pledge.SealOptions).
type SealOptions = native.SealOptions

// SealPackage seals a package template for one target (see cengine/pledge.SealPackage).
func SealPackage(o SealOptions) (json.RawMessage, error) { return native.SealPackage(o) }

// FileDigest returns the SHA-256 (hex) of a regular file, computed by the engine.
func FileDigest(path string) (string, error) { return native.FileDigest(path) }

// TreeDigest returns the engine's directory digest of dir under root, for a tree artifact.
func TreeDigest(root, dir string) (string, error) { return native.TreeDigest(root, dir) }
