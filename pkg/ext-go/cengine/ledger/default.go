package ledger

import (
	"github.com/webong/ext/pkg/ext-go/cengine/driver"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

// SharedLibrary is where purego finds the ledger: EXT_LEDGER_LIBRARY, the copy the program carries
// (ext bundle fetch -lib ext_ledger -driver purego), or ext-lib/libext_ledger beside the executable,
// where Ext's release bundle lays it out.
var SharedLibrary = library.Shared{Env: "EXT_LEDGER_LIBRARY", File: "ext_ledger"}

// Default binds the ledger through the driver EXT_ENGINE names (cgo, c2go or purego), or with it unset
// the best this program holds: a cgo or c2go driver the program imports registers itself, and purego
// is always there. A missing library is an error, never a Go fallback.
func Default() (*Library, error) {
	want, err := driver.FromEnvironment()
	if err != nil {
		return nil, err
	}
	return Select(want)
}

// Select binds the ledger through the driver called want (driver.Auto for the best this program
// holds), never another one.
func Select(want driver.Name) (*Library, error) {
	i, _, err := library.Select("ext_ledger", 1, want, SharedLibrary)
	if err != nil {
		return nil, err
	}
	return BindInterface(i)
}
