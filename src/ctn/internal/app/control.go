package app

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	cpledge "github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/graphcall"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/home"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
)

// control returns what reaches ext.sandbox.admission/v1. When a host runs ctn as one of its packages
// it routes the call: the host is ext or any other that honours the package plan, and ctn knows
// nothing of which. With no host, ctn is the host: it asks the engine's execution graph to start
// the installed, approved package that serves the contract and makes the call itself. Either way
// the provider is whichever package the store's plan names; ctn imports and launches none by name.
func control(ctx context.Context) pledge.ReverseCaller {
	if caller := pledge.ReverseFrom(ctx); caller != nil {
		return caller
	}
	return graphControl{}
}

type graphControl struct{}

func (graphControl) Call(ctx context.Context, contract pledge.ContractRef, operation string, payload json.RawMessage) (json.RawMessage, error) {
	lib, path, err := engineLibrary()
	if err != nil {
		return nil, fmt.Errorf("%w: %v", errNoControl, err)
	}
	environment := os.Environ()
	if path != "" {
		environment = append(environment, "EXT_PLEDGE_LIBRARY="+path)
	}
	raw, err := graphcall.Call(ctx, graphcall.Options{Library: lib, Root: home.Packages(), Environment: environment}, contract, operation, payload)
	if errors.Is(err, graphcall.ErrNoProvider) || errors.Is(err, graphcall.ErrNotApproved) || errors.Is(err, graphcall.ErrAmbiguous) {
		return nil, fmt.Errorf("%w: %v (install a package that serves %s with ext package install, then ext package trust)", errNoControl, err, contract.Name+"/"+contract.Version)
	}
	return raw, err
}

// errNoControl means nothing could be asked to admit a runner, so nothing ran.
var errNoControl = errors.New("no control service")

// engineLibrary opens the plugin engine: EXT_PLEDGE_LIBRARY, a library the program was built
// with, or ext-lib beside the executable, where the release bundle lays it out.
func engineLibrary() (*library.Described, string, error) {
	// The engine's file goes to the packages it starts (EXT_PLEDGE_LIBRARY), so this is purego's copy.
	native, err := cpledge.SharedLibrary.Open(cpledge.Prefix)
	if err != nil {
		return nil, "", fmt.Errorf("the plugin engine is unavailable (set EXT_PLEDGE_LIBRARY): %w", err)
	}
	path := native.Path()
	api, err := library.BindInterface(native, cpledge.Prefix, cpledge.ABIVersion)
	if err != nil {
		return nil, "", err
	}
	lib, err := library.Describe(api)
	if err != nil {
		return nil, "", err
	}
	return lib, path, nil
}
