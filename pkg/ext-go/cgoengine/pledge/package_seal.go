package pledge

import "encoding/json"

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
	err := libraryCall("package_seal", o, &out)
	return out, err
}
