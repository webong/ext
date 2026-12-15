package app

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"runtime"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	plugin "github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
	"github.com/webong/ext/pkg/ext-go/cgoengine/plugin/host/graphcall"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/home"
)

// containment returns what reaches cto.admission/v1. When a host runs ctn as one of its packages
// it routes the call: the host is ext or any other that honours the package plan, and ctn knows
// nothing of which. With no host, ctn is the host: it asks the engine's execution graph to start
// the installed, approved package that serves the contract and makes the call itself. Either way
// the provider is whichever package the store's plan names; ctn imports and launches none by name.
func containment(ctx context.Context) plugin.ReverseCaller {
	if caller := plugin.ReverseFrom(ctx); caller != nil {
		return caller
	}
	return graphContainment{}
}

type graphContainment struct{}

func (graphContainment) Call(ctx context.Context, contract plugin.ContractRef, operation string, payload json.RawMessage) (json.RawMessage, error) {
	lib, path, err := engineLibrary()
	if err != nil {
		return nil, fmt.Errorf("%w: %v", errNoContainment, err)
	}
	environment := os.Environ()
	if path != "" {
		environment = append(environment, "EXT_PLUGIN_LIBRARY="+path)
	}
	raw, err := graphcall.Call(ctx, graphcall.Options{Library: lib, Root: home.Packages(), Environment: environment}, contract, operation, payload)
	if errors.Is(err, graphcall.ErrNoProvider) || errors.Is(err, graphcall.ErrNotApproved) || errors.Is(err, graphcall.ErrAmbiguous) {
		return nil, fmt.Errorf("%w: %v (install a package that serves %s with ext package install, then ext package trust)", errNoContainment, err, contract.Name+"/"+contract.Version)
	}
	return raw, err
}

// errNoContainment means nothing could be asked to admit a runner, so nothing ran.
var errNoContainment = errors.New("no containment service")

// engineLibrary opens the plugin engine: EXT_PLUGIN_LIBRARY, a library the program was built
// with, or ext-lib beside the executable, where the release bundle lays it out.
func engineLibrary() (*library.Described, string, error) {
	var native *library.Library
	var err error
	path := os.Getenv("EXT_PLUGIN_LIBRARY")
	switch {
	case path != "":
		native, err = library.Open(path)
	default:
		if _, ok := library.Provided("ext_plugin"); ok {
			native, err = library.OpenProvided("ext_plugin", "")
			break
		}
		name := "libext_plugin_host.so"
		switch runtime.GOOS {
		case "darwin":
			name = "libext_plugin_host.dylib"
		case "windows":
			name = "ext_plugin_host.dll"
		}
		exe, e := os.Executable()
		if e != nil {
			return nil, "", e
		}
		path = filepath.Join(filepath.Dir(exe), "ext-lib", name)
		native, err = library.Open(path)
	}
	if err != nil {
		return nil, "", fmt.Errorf("the plugin engine is unavailable (set EXT_PLUGIN_LIBRARY): %w", err)
	}
	api, err := library.BindInterface(native, "ext_plugin", 1)
	if err != nil {
		return nil, "", err
	}
	lib, err := library.Describe(api)
	if err != nil {
		return nil, "", err
	}
	return lib, path, nil
}
