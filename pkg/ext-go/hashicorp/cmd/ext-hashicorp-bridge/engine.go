package main

import (
	"fmt"
	"os"
	"path/filepath"
	"runtime"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

// openEngine opens the canonical plugin engine through its described interface: the library
// EXT_PLUGIN_LIBRARY names, else the ext-lib directory beside this executable (where a release
// bundle puts it).
func openEngine() (*library.Described, error) {
	var native *library.Library
	var err error
	if path := os.Getenv("EXT_PLUGIN_LIBRARY"); path != "" {
		native, err = library.Open(path)
	} else {
		name := map[string]string{"darwin": "libext_plugin_host.dylib", "windows": "ext_plugin_host.dll"}[runtime.GOOS]
		if name == "" {
			name = "libext_plugin_host.so"
		}
		exe, e := os.Executable()
		if e != nil {
			return nil, e
		}
		native, err = library.Open(filepath.Join(filepath.Dir(exe), "ext-lib", name))
	}
	if err != nil {
		return nil, fmt.Errorf("canonical plugin engine unavailable (set EXT_PLUGIN_LIBRARY): %w", err)
	}
	api, err := library.BindInterface(native, "ext_plugin", 1)
	if err != nil {
		return nil, err
	}
	return library.Describe(api)
}
