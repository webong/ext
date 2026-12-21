//go:build !cgo || !ext_pledge_cgo

package linked

import (
	"errors"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
)

var errUnavailable = errors.New("pledge: the linked C driver requires cgo and the ext_pledge_cgo build tag")

// Driver is nil without the linked engine.
func Driver() library.Driver { return nil }

// Bind reports that this build holds no linked engine; it never falls back to another driver.
func Bind() (*pledge.Library, error) { return nil, errUnavailable }
