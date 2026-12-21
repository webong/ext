package pledge

import (
	"encoding/json"
	"time"
)

// RunOptions describe one run of an installed package's command, as the library's package_run
// takes it: the package is reviewed (against ReviewedDigest and/or the trust record of Trust),
// copied privately, run once as `<entrypoint> <Operation>` with exactly Environment, and the copy
// removed. With Adapter, the arguments and environment are those of the ext.adapter contract
// instead (see AdapterRequest). The caller owns policy: what to run and what the output means.
type RunOptions struct {
	PackagesRoot                string // the installed store's root
	Home                        string // whose package writer lock the copy is made under
	ID                          string
	Layout                      *RunLayout // nil: the legacy plugin.json layout
	Trust                       *RunTrust  // the trust record the package must have; and/or
	ReviewedDigest              string     // the directory digest the caller reviewed
	Contract, Version, Protocol string
	OS, Arch                    string   // empty: this platform
	Operation                   string   // the command's one argument
	Environment                 []string // NAME=value, and nothing else
	Adapter                     *AdapterRequest
	TempRoot                    string        // empty: the system's
	Timeout                     time.Duration // up to an hour
	MaxStdout                   int           // up to 64 MiB
	MaxStderr                   int           // kept; the rest is dropped (up to 1 MiB)
}

// AdapterRequest is an ext.adapter invocation as a host makes it, for a Protocol of ext.adapter. The library lays
// out the arguments the contract gives the operation (`list`, `observe`, `inventory`: none;
// `programs`: Arguments; `validate`, `doctor`: Selection; any other: Selection when it is set,
// `--`, then Arguments) and sets EXT_ADAPTER_API (Version), EXT_ADAPTER_NAME (ID),
// EXT_ADAPTER_COMMAND (Command, or the ID), EXT_ADAPTER_REAL_COMMAND, EXT_PROJECT_DIR, EXT_PROFILE
// and EXT_ADAPTER_VALUE_<KEY> over Environment, dropping any it already had.
type AdapterRequest struct {
	Selection   *string           `json:"selection,omitempty"` // nil: none
	Arguments   []string          `json:"arguments,omitempty"`
	Values      map[string]string `json:"values,omitempty"` // keys of letters, digits and '_'
	Command     string            `json:"command,omitempty"`
	RealCommand string            `json:"real_command,omitempty"`
	Project     string            `json:"project,omitempty"`
	Profile     string            `json:"profile,omitempty"`
}

// RunLayout is the manifest layout of the store, as the store's own.
type RunLayout struct {
	ManifestPath string `json:"manifest_path"`
	FallbackPath string `json:"fallback_path,omitempty"`
}

// RunTrust names a trust file and the scope the package must be trusted in.
type RunTrust struct {
	Path  string `json:"path"`
	Scope string `json:"scope"`
}

// Run states: how the command ended. A package that may not run is an error instead.
const (
	RunOK            = "ok"             // exit status 0
	RunFailed        = "failed"         // another exit status
	RunTimeout       = "timeout"        // killed at the time limit
	RunTooLarge      = "too_large"      // killed at the output limit
	RunInvalidOutput = "invalid_output" // exited 0 with output that is not UTF-8
)

// RunResult is what a run left: its state, exit status (-1 when it was killed), what it wrote to
// standard output (empty for RunInvalidOutput) and the start of its standard error.
type RunResult struct {
	State  string `json:"state"`
	Exit   int    `json:"exit"`
	Stdout string `json:"stdout"`
	Stderr string `json:"stderr"`
}

// RunPackage runs one installed package's command in C (lib/pledge's package_run): the same
// review, private copy, bounds and clean-up for every host. It blocks until the command ends or
// the time limit passes. A package that is not trusted, not as reviewed, or has no such command
// returns a *library.CodeError named for the engine's status (denied, mismatch, unsupported).
func (lib *Library) RunPackage(o RunOptions) (RunResult, error) {
	var out RunResult
	err := lib.api.Library().Call("package_run", o, &out)
	return out, err
}

// MarshalJSON writes the options as package_run's input.
func (o RunOptions) MarshalJSON() ([]byte, error) {
	in := map[string]any{
		"packages_root": o.PackagesRoot, "home": o.Home, "id": o.ID,
		"contract": o.Contract, "version": o.Version, "protocol": o.Protocol,
		"operation": o.Operation, "environment": o.Environment,
		"timeout_ms": o.Timeout.Milliseconds(), "max_stdout": o.MaxStdout, "max_stderr": o.MaxStderr,
	}
	if in["environment"].([]string) == nil {
		in["environment"] = []string{}
	}
	for key, value := range map[string]string{"reviewed_digest": o.ReviewedDigest, "os": o.OS, "arch": o.Arch, "temp_root": o.TempRoot} {
		if value != "" {
			in[key] = value
		}
	}
	if o.Layout != nil {
		in["layout"] = o.Layout
	}
	if o.Trust != nil {
		in["trust"] = o.Trust
	}
	if o.Adapter != nil {
		in["adapter"] = o.Adapter
	}
	return json.Marshal(in)
}

// AdapterCall names an adapter invocation for a host that starts the adapter itself, streaming
// its input and output: Executable is the reviewed adapter's entrypoint, ID its package id,
// Version the adapter API version, and Environment the base the contract's variables are set over.
type AdapterCall struct {
	Executable  string         `json:"executable"`
	ID          string         `json:"id"`
	Version     string         `json:"version"`
	Operation   string         `json:"operation"`
	Environment []string       `json:"environment"`
	Adapter     AdapterRequest `json:"adapter"`
}

// AdapterCommand is what to start: Program with Arguments (argv[0] included) and exactly
// Environment.
type AdapterCommand struct {
	Program     string   `json:"program"`
	Arguments   []string `json:"arguments"`
	Environment []string `json:"environment"`
}

// AdapterCommand lays out an adapter invocation as the adapter contract gives it (lib/pledge's
// adapter_invocation), the same arguments and environment RunPackage uses. Review and trust are
// the caller's, before it starts the command.
func (lib *Library) AdapterCommand(c AdapterCall) (AdapterCommand, error) {
	if c.Environment == nil {
		c.Environment = []string{}
	}
	var out AdapterCommand
	err := lib.api.Library().Call("adapter_invocation", c, &out)
	return out, err
}
