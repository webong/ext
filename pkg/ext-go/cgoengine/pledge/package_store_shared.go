//go:build !(ext_cengine && cgo && (darwin || linux || windows))

package pledge

import (
	native "github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/storelayout"
	hosttrust "github.com/webong/ext/pkg/ext-go/cengine/pledge/trust"
)

// The package store, trust and digests are cengine/pledge's, on the engine it binds (Default).
type (
	PackageStore        = native.PackageStore
	LayeredPackageStore = native.LayeredPackageStore
)

func OpenPackageStore(root string, limits PackageStoreLimits) (*PackageStore, error) {
	return native.OpenPackageStore(root, limits)
}
func OpenPackageStoreWithLayout(root string, limits PackageStoreLimits, layout storelayout.Layout) (*PackageStore, error) {
	return native.OpenPackageStoreWithLayout(root, limits, layout)
}
func OpenLayeredPackageStore(roots []string, limits PackageStoreLimits) (*LayeredPackageStore, error) {
	return native.OpenLayeredPackageStore(roots, limits)
}
func OpenLayeredPackageStoreWithLayout(roots []string, limits PackageStoreLimits, layout storelayout.Layout) (*LayeredPackageStore, error) {
	return native.OpenLayeredPackageStoreWithLayout(roots, limits, layout)
}
func StoreDigest(root, id string) (string, error) { return native.StoreDigest(root, id) }
func TrustStateOf(path, scope, id, digest string) (hosttrust.State, error) {
	return native.TrustStateOf(path, scope, id, digest)
}
func TrustRecord(path, scope, id, digest string) error { return native.TrustRecord(path, scope, id, digest) }
func TrustRevoke(path, scope, id string) error         { return native.TrustRevoke(path, scope, id) }

func libraryCall(operation string, input, output any) error {
	return native.EngineValue(operation, input, output)
}

// EngineValue runs a pure engine service with a JSON-encoded input and decodes
// the result into output (nil to discard it). See lib/pledge/services.md for the
// operations.
func EngineValue(operation string, input any, output any) error {
	return native.EngineValue(operation, input, output)
}

// VerifyPackage validates a package manifest (JSON) and checks the artifacts it
// lists under root, in C.
func VerifyPackage(manifest []byte, root string) error { return native.VerifyPackage(manifest, root) }

// DirectoryDigest is the digest of every regular file under root.
func DirectoryDigest(root string) (string, error) { return native.DirectoryDigest(root) }

// ArtifactDigest returns the digest of one artifact under root (see cengine/pledge.ArtifactDigest).
func ArtifactDigest(root, path string, tree bool) (string, error) {
	return native.ArtifactDigest(root, path, tree)
}
