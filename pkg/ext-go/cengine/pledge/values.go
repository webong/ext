package pledge

import (
	"encoding/json"
	"strings"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
)

// EngineValue runs a pure engine service with a JSON-encoded input and decodes
// the result into output (nil to discard it). See lib/pledge/services.md for the
// operations.
func EngineValue(operation string, input any, output any) error {
	return storeLibraryCall(operation, input, output)
}

// VerifyPackage validates a package manifest (JSON) and checks the artifacts it
// lists under root, in C. The application must protect reviewed files against
// modification and separately establish trust.
func VerifyPackage(manifest []byte, root string) error {
	if len(manifest) == 0 || strings.IndexByte(root, 0) >= 0 || !json.Valid(manifest) {
		return plugin.ErrInvalid
	}
	return storeLibraryCall("package_verify", map[string]any{"manifest": json.RawMessage(manifest), "root": root}, nil)
}

// DirectoryDigest is the digest of every regular file under root.
func DirectoryDigest(root string) (string, error) {
	if strings.IndexByte(root, 0) >= 0 {
		return "", plugin.ErrInvalid
	}
	var out string
	err := storeLibraryCall("directory_digest", map[string]any{"root": root}, &out)
	return out, err
}

// ArtifactDigest returns the digest of one artifact under root, addressed by a
// portable relative path, never following symbolic links: the SHA-256 of a
// file, or for a tree the directory digest of a directory that holds at least
// one file.
func ArtifactDigest(root, path string, tree bool) (string, error) {
	if strings.IndexByte(root, 0) >= 0 || strings.IndexByte(path, 0) >= 0 {
		return "", plugin.ErrInvalid
	}
	var out string
	err := storeLibraryCall("artifact_digest", map[string]any{"root": root, "path": path, "tree": tree}, &out)
	return out, err
}
