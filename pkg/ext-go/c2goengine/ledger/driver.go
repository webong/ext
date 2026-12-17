//go:build ext_ledger_c2go && (darwin || linux) && (amd64 || arm64)

// Package ledger binds the canonical ledger through translated C.
package ledger

import (
	"github.com/webong/ext/pkg/ext-go/c2goengine/ledger/internal/ccgo"
	"github.com/webong/ext/pkg/ext-go/cengine/driver"
	model "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

// A program that imports this package (built with ext_ledger_c2go) has the c2go driver:
// cengine/ledger.Default chooses it unless EXT_ENGINE names another.
func init() { library.Register("ext_ledger", driver.C2Go, ccgo.Driver{}) }

func Bind() (*model.Library, error) {
	api, err := library.FromDriver(ccgo.Driver{}, "ext_ledger", 1)
	if err != nil {
		return nil, err
	}
	return model.BindInterface(api)
}
