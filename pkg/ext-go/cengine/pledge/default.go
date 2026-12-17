package pledge

import (
	"github.com/webong/ext/pkg/ext-go/cengine/driver"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

// SharedLibrary is where purego finds the engine: EXT_PLEDGE_LIBRARY, the copy the program carries
// (ext bundle fetch -lib ext_pledge -driver purego), or ext-lib/libext_pledge_host beside the
// executable, where Ext's release bundle lays it out.
var SharedLibrary = library.Shared{Env: "EXT_PLEDGE_LIBRARY", File: "ext_pledge_host"}

// Default binds the engine through the driver EXT_ENGINE names (cgo, c2go or purego), or with it unset
// the best this program holds: a cgo or c2go driver the program imports registers itself, and purego
// is always there. There is no fallback to another driver or to a Go host: a missing library is an
// error.
func Default() (*Library, error) {
	want, err := driver.FromEnvironment()
	if err != nil {
		return nil, err
	}
	return Select(want)
}

// Select binds the engine through the driver called want (driver.Auto for the best this program
// holds), never another one.
func Select(want driver.Name) (*Library, error) {
	i, _, err := library.Select(Prefix, ABIVersion, want, SharedLibrary)
	if err != nil {
		return nil, err
	}
	return BindInterface(i)
}
