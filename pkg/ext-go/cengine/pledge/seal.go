package pledge

import (
	"encoding/json"
	"path/filepath"
)

// SealOptions names a package template and the one target it is sealed for (lib/pledge's
// package_seal). Root holds the artifacts the template declares; they are read in place.
type SealOptions struct {
	Manifest     json.RawMessage `json:"manifest"`
	Root         string          `json:"root"`
	ManifestPath string          `json:"manifest_path,omitempty"` // "" is ext.json
	OS           string          `json:"os"`
	Arch         string          `json:"arch"`
}

// SealPackage seals a package template for one target and returns the sealed manifest in its
// canonical form. Artifacts for another target are dropped with the entrypoints and assets that
// use them; each kept artifact gets its digest, and the target when it names none; an empty
// revision becomes the digest of the sole entrypoint's artifact, or else of the canonical
// manifest. A digest or revision the template gives is never replaced. Writing the sealed
// manifest is the caller's. Sealing is the engine's, so every host seals the same bytes.
func SealPackage(o SealOptions) (json.RawMessage, error) {
	var out json.RawMessage
	err := storeLibraryCall("package_seal", o, &out)
	return out, err
}

// FileDigest returns the SHA-256 (hex) of a regular file, computed by the engine,
// which never follows a symbolic link.
func FileDigest(path string) (string, error) {
	return ArtifactDigest(filepath.Dir(path), filepath.Base(path), false)
}

// TreeDigest returns the engine's directory digest of the directory dir (a
// slash-separated portable path) under root, for an artifact of kind tree. The
// directory must hold at least one file and only regular files and directories.
func TreeDigest(root, dir string) (string, error) { return ArtifactDigest(root, dir, true) }
