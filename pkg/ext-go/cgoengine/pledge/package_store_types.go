package pledge

import native "github.com/webong/ext/pkg/ext-go/cengine/pledge"

// The installed package store's records are cengine/pledge's.
type (
	PackageStoreLimits = native.PackageStoreLimits
	PackageEntrypoint  = native.PackageEntrypoint
	PackageRecord      = native.PackageRecord
	PackageCheck       = native.PackageCheck
)

// ErrPackageExists reports an install over an existing package.
var ErrPackageExists = native.ErrPackageExists
