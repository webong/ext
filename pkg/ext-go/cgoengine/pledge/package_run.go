package pledge

import native "github.com/webong/ext/pkg/ext-go/cengine/pledge"

// Running an installed package once, and invoking an adapter, are the engine's (lib/pledge's
// package_run and adapter_invocation): review, private copy, bounds and the adapter contract's
// arguments and environment are the same for every host.
type (
	RunOptions     = native.RunOptions
	RunLayout      = native.RunLayout
	RunTrust       = native.RunTrust
	RunResult      = native.RunResult
	AdapterRequest = native.AdapterRequest
	AdapterCall    = native.AdapterCall
	AdapterCommand = native.AdapterCommand
)

// Run states, as RunResult.State.
const (
	RunOK            = native.RunOK
	RunFailed        = native.RunFailed
	RunTimeout       = native.RunTimeout
	RunTooLarge      = native.RunTooLarge
	RunInvalidOutput = native.RunInvalidOutput
)

// RunPackage runs one installed package's command once (see native.Library.RunPackage).
func RunPackage(o RunOptions) (RunResult, error) {
	var out RunResult
	err := libraryCall("package_run", o, &out)
	return out, err
}

// PrepareAdapter lays out an adapter invocation for a host that starts it itself
// (see native.Library.AdapterCommand). Review and trust come first, and are the caller's.
func PrepareAdapter(c AdapterCall) (AdapterCommand, error) {
	if c.Environment == nil {
		c.Environment = []string{}
	}
	var out AdapterCommand
	err := libraryCall("adapter_invocation", c, &out)
	return out, err
}
