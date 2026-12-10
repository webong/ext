// Package processowner opens CTO's C-owned process graph. CTO supplies policy.
package processowner

import (
	"fmt"
	"os"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

func Open() (*library.Object, error) {
	var native *library.Library
	var err error
	if path := os.Getenv("EXT_PLUGIN_LIBRARY"); path != "" {
		native, err = library.Open(path)
	} else if _, ok := library.Provided("ext_plugin"); ok {
		native, err = library.OpenProvided("ext_plugin", "")
	} else {
		return nil, fmt.Errorf("CTO execution requires EXT_PLUGIN_LIBRARY or a provided ext_plugin library")
	}
	if err != nil {
		return nil, err
	}
	api, err := library.BindInterface(native, "ext_plugin", 1)
	if err != nil {
		return nil, err
	}
	lib, err := library.Describe(api)
	if err != nil {
		return nil, err
	}
	return lib.Open("execution_graph", map[string]any{"mode": "commands"}, nil)
}
