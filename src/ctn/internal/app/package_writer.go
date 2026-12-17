package app

import (
	"fmt"

	cpledge "github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/home"
)

// The trust ledger always belongs to EXT_HOME, including when an older caller
// overrides the intelligence store. Use the same boundary as ext package and
// native package_writer consumers throughout publication and trust changes.
func acquirePackageWriter() (func(), error) {
	lib, err := cpledge.Default()
	if err != nil {
		return nil, fmt.Errorf("ctn: package writer: %w", err)
	}
	release, err := lib.AcquirePackageWriter(home.Config())
	if err != nil {
		return nil, fmt.Errorf("ctn: package %w", err)
	}
	return func() { _ = release() }, nil
}
