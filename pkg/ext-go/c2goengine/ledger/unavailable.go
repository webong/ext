//go:build !ext_ledger_c2go || (!darwin && !linux) || (!amd64 && !arm64)

package ledger

import (
	"fmt"
	"github.com/webong/ext/pkg/ext-go/cengine/driver"
	model "github.com/webong/ext/pkg/ext-go/cengine/ledger"
)

func Bind() (*model.Library, error) {
	return nil, fmt.Errorf("ledger: generate the C translation and build with ext_ledger_c2go on supported 64-bit POSIX targets: %w", driver.ErrUnavailable)
}
