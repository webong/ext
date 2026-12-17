//go:build ext_c2go && ((darwin && amd64) || (darwin && arm64) || (linux && amd64) || (linux && arm64))

package pledge

import (
	"github.com/webong/ext/pkg/ext-go/c2goengine/pledge/internal/ccgo"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
)

// A program that imports this package (built with ext_c2go, on a platform with the host profile)
// has the c2go driver of lib/pledge, which the translation registers: cengine/pledge.Default
// chooses it over purego unless EXT_ENGINE names another.

// Bind binds cengine/pledge to the translated engine. It never falls back to another driver.
func Bind() (*pledge.Library, error) {
	i, err := library.FromDriver(ccgo.Driver{}, pledge.Prefix, pledge.ABIVersion)
	if err != nil {
		return nil, err
	}
	return pledge.BindInterface(i)
}
