//go:build !ext_c2go || !((darwin && amd64) || (darwin && arm64) || (linux && amd64) || (linux && arm64))

package pledge

import (
	"fmt"

	"github.com/webong/ext/pkg/ext-go/cengine/driver"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
)

// Bind reports that this build holds no translated engine interface: it needs the translation, the
// ext_c2go tag and a platform with the host profile (64-bit Linux or macOS). It never falls back.
func Bind() (*pledge.Library, error) {
	return nil, fmt.Errorf("pledge: generate the C translation and build with ext_c2go on 64-bit Linux or macOS: %w", driver.ErrUnavailable)
}
