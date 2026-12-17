// Package processowner opens CTO's C-owned process graph. CTO supplies policy.
package processowner

import (
	"fmt"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
)

func Open() (*library.Object, error) {
	lib, err := pledge.Default()
	if err != nil {
		return nil, fmt.Errorf("CTO execution: %w", err)
	}
	return lib.Objects().Open("execution_graph", map[string]any{"mode": "commands"}, nil)
}
