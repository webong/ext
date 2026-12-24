// Package graphcall makes one call to an installed provider through the engine's execution
// graph, hosted by the calling process. It is for a program that needs a capability another
// package serves and may run without any ext command around it: the program is the host. The
// graph is the one every host uses: it plans the routes from the packages' declarations, starts
// the reviewed provider (and anything the provider requires) in dependency order, routes the
// call, and stops everything when the call returns.
//
// The caller supplies policy. A package takes part only when its digest is approved in the trust
// ledger of the package store for the contract being called, and no provider is chosen by name:
// the installed packages that serve the operation are the candidates.
package graphcall

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"slices"
	"strings"
	"sync"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/storelayout"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

var (
	// ErrNoProvider means no installed package serves the operation.
	ErrNoProvider = errors.New("graphcall: no installed package serves the operation")
	// ErrNotApproved means packages serve the operation but none is approved in the trust ledger.
	ErrNotApproved = errors.New("graphcall: the packages that serve the operation are not approved")
	// ErrAmbiguous means more than one approved package serves the operation.
	ErrAmbiguous = errors.New("graphcall: more than one approved package serves the operation")
)

// CommandMetadataKey declares the commands of a package that the host starts as command guests
// (ext.command/v1). A provider is started on the command socket when an entrypoint declares the
// socket transport or it declares a socket command; any other is started as a plain process that
// speaks the plugin protocol on its standard streams.
const CommandMetadataKey = "ext.command/v1"

// TrustFile is the name of the trust ledger inside a package store's root.
const TrustFile = ".package-trust.json"

// Options say where the packages are and what the caller allows.
type Options struct {
	// Library is the described plugin engine library.
	Library *library.Described
	// Root is the package store's root (the directory holding one directory per package).
	Root string
	// Layout is the store's layout; the zero value is ext's.
	Layout storelayout.Layout
	// Environment is the environment of started providers, as KEY=value entries; later entries
	// win. A provider started as a command gets the calling process's environment when this is
	// nil; any other gets the engine's scrubbed base plus these entries. Entries beginning
	// EXT_COMMAND_ are always replaced by the graph.
	Environment []string
	// WorkingDirectory is the providers' working directory; empty uses the caller's.
	WorkingDirectory string
	// StartTimeout bounds starting the graph; zero uses five seconds.
	StartTimeout time.Duration
}

// Caller makes calls with fixed options. It implements plugin.ReverseCaller, so a program
// written to be called back by a host can use it unchanged when it has no host.
type Caller struct {
	Options Options
}

// Call implements plugin.ReverseCaller.
func (c Caller) Call(ctx context.Context, contract plugin.ContractRef, operation string, payload json.RawMessage) (json.RawMessage, error) {
	return Call(ctx, c.Options, contract, operation, payload)
}

type row struct {
	Manifest  packagekit.Manifest `json:"manifest"`
	Directory string              `json:"directory,omitempty"`
	Launch    map[string]any      `json:"launch,omitempty"`
}

func scope(ref plugin.ContractRef) string { return ref.Name + "/" + ref.Version }

func (o Options) layout() storelayout.Layout {
	if o.Layout == (storelayout.Layout{}) {
		return storelayout.Ext()
	}
	return o.Layout
}

// approved reports whether the package's current digest is approved for the contract, and returns
// the digest the graph will pin.
func (o Options) approved(id string, ref plugin.ContractRef) (string, bool, error) {
	var digest, state string
	if err := o.Library.Library().Call("store_digest", map[string]any{"root": o.Root, "id": id, "layout": o.layout()}, &digest); err != nil {
		return "", false, err
	}
	if err := o.Library.Library().Call("trust_state", map[string]any{
		"path": filepath.Join(o.Root, TrustFile), "scope": scope(ref), "id": id, "digest": digest,
	}, &state); err != nil {
		return "", false, err
	}
	return digest, state == "trusted", nil
}

// Providers returns the manifests of the installed packages that serve the operation, and which
// of them are approved for the contract.
func Providers(options Options, contract plugin.ContractRef, operation string) (candidates, approved []packagekit.Manifest, err error) {
	if options.Library == nil || options.Root == "" {
		return nil, nil, errors.New("graphcall: a library and a package root are required")
	}
	store, err := options.Library.Open("store", map[string]any{"root": options.Root, "layout": options.layout()}, nil)
	if err != nil {
		return nil, nil, err
	}
	defer store.Close()
	var rows []row
	if err := store.Call("list", nil, &rows); err != nil {
		return nil, nil, err
	}
	for _, r := range rows {
		if _, err := r.Manifest.Descriptor.Lookup(contract, operation); err != nil {
			continue
		}
		candidates = append(candidates, r.Manifest)
		if _, ok, err := options.approved(r.Manifest.Name(), contract); err != nil {
			return nil, nil, err
		} else if ok {
			approved = append(approved, r.Manifest)
		}
	}
	return candidates, approved, nil
}

// Call starts the approved provider of contract's operation in a graph this process hosts, makes
// the call with payload and closes the graph. A refusal by the provider is a *plugin.RemoteError.
// The call is bounded by ctx's deadline, or thirty seconds without one.
func Call(ctx context.Context, options Options, contract plugin.ContractRef, operation string, payload json.RawMessage) (_ json.RawMessage, resultErr error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	candidates, approved, err := Providers(options, contract, operation)
	if err != nil {
		return nil, err
	}
	switch {
	case len(candidates) == 0:
		return nil, fmt.Errorf("%w: %s %s", ErrNoProvider, scope(contract), operation)
	case len(approved) == 0:
		return nil, fmt.Errorf("%w: %s", ErrNotApproved, names(candidates))
	case len(approved) > 1:
		return nil, fmt.Errorf("%w: %s", ErrAmbiguous, names(approved))
	}
	root := approved[0]

	store, err := options.Library.Open("store", map[string]any{"root": options.Root, "layout": options.layout()}, nil)
	if err != nil {
		return nil, err
	}
	defer store.Close()
	var rows []row
	if err := store.Call("list", nil, &rows); err != nil {
		return nil, err
	}
	directory := options.WorkingDirectory
	if directory == "" {
		if directory, err = os.Getwd(); err != nil {
			return nil, err
		}
	}
	null, err := os.OpenFile(os.DevNull, os.O_RDWR, 0)
	if err != nil {
		return nil, err
	}
	defer null.Close()
	for i := range rows {
		launch := map[string]any{"kind": "process", "working_directory": directory}
		if len(options.Environment) > 0 {
			environment, err := cleanEnvironment(options.Environment)
			if err != nil {
				return nil, err
			}
			launch["environment"] = environment
		}
		if hostsAsCommand(rows[i].Manifest) {
			launch["kind"] = "command"
			environment, err := commandEnvironment(rows[i].Manifest, options.Environment)
			if err != nil {
				return nil, err
			}
			launch["environment"] = environment
			launch["standard"] = []uintptr{null.Fd(), os.Stderr.Fd(), os.Stderr.Fd()}
		}
		rows[i].Launch = launch
	}
	config := map[string]any{
		"packages": rows, "os": runtime.GOOS, "arch": runtime.GOARCH, "max_hosts": 128, "temp_root": os.TempDir(),
		"root":   map[string]any{"identity": root.Descriptor.Identity, "contract": contract},
		"layout": options.layout(),
	}
	// Policy: a reverse call is allowed only inside a call in flight, along the route the plan declared.
	handlers := library.Handlers{"reverse_authorize": func(data json.RawMessage) (any, error) {
		var event struct{ Request plugin.Request }
		if err := json.Unmarshal(data, &event); err != nil {
			return nil, err
		}
		if event.Request.Parent == "" {
			return nil, plugin.ErrDenied
		}
		return nil, nil
	}}
	graph, err := options.Library.Open("execution_graph", config, handlers)
	if err != nil {
		return nil, err
	}
	var once sync.Once
	closeGraph := func() { once.Do(func() { resultErr = errors.Join(resultErr, graph.Close()) }) }
	defer closeGraph()
	stop := context.AfterFunc(ctx, func() { _ = graph.Close() })
	defer stop()

	var plan struct {
		Nodes []struct{ Identity plugin.Identity }
	}
	if err := graph.Call("plan", nil, &plan); err != nil {
		return nil, err
	}
	byIdentity := map[plugin.Identity]string{}
	for _, r := range rows {
		byIdentity[r.Manifest.Descriptor.Identity] = r.Manifest.Name()
	}
	reviews := []map[string]any{}
	seen := map[plugin.Identity]bool{}
	for _, node := range plan.Nodes {
		if seen[node.Identity] {
			continue
		}
		seen[node.Identity] = true
		id, installed := byIdentity[node.Identity]
		if !installed {
			return nil, errors.New("graphcall: the plan names a package that is not installed")
		}
		var digest string
		var ok bool
		var err error
		if id == root.Name() {
			digest, ok, err = options.approved(id, contract)
		} else {
			// A package the provider requires is approved for a contract it serves; the approval
			// of reviewed bytes is what the graph pins.
			digest, ok, err = options.approvedAny(id, rows)
		}
		if err != nil {
			return nil, err
		}
		if !ok {
			return nil, fmt.Errorf("%w: %s", ErrNotApproved, id)
		}
		reviews = append(reviews, map[string]any{"identity": node.Identity, "digest": digest})
	}
	startTimeout := options.StartTimeout
	if startTimeout <= 0 {
		startTimeout = 5 * time.Second
	}
	if err := graph.Call("start", map[string]any{"reviews": reviews, "timeout_ms": startTimeout.Milliseconds()}, nil); err != nil {
		if canceled := ctx.Err(); canceled != nil {
			return nil, canceled
		}
		return nil, err
	}
	timeout := 30 * time.Second
	if deadline, ok := ctx.Deadline(); ok {
		timeout = max(time.Until(deadline), time.Millisecond)
	}
	var envelope plugin.Response
	err = graph.Call("call", map[string]any{
		"call": map[string]any{"contract": contract, "operation": operation, "payload": payload}, "timeout_ms": timeout.Milliseconds(),
	}, &envelope)
	if err != nil {
		if canceled := ctx.Err(); canceled != nil {
			return nil, canceled
		}
		return nil, err
	}
	if envelope.Error != nil {
		return nil, envelope.Error
	}
	return envelope.Payload, nil
}

// approvedAny reports whether a package is approved for any contract it declares:
// `ext package trust` records an approval for every contract a package serves.
func (o Options) approvedAny(id string, rows []row) (string, bool, error) {
	for _, r := range rows {
		if r.Manifest.Name() != id {
			continue
		}
		for _, c := range r.Manifest.Descriptor.Contracts {
			if digest, ok, err := o.approved(id, c.ContractRef); err != nil || ok {
				return digest, ok, err
			}
		}
	}
	return "", false, nil
}

func names(manifests []packagekit.Manifest) string {
	out := make([]string, len(manifests))
	for i, m := range manifests {
		out[i] = m.Name()
	}
	slices.Sort(out)
	return strings.Join(out, ", ")
}

// hostsAsCommand reports whether the package is started on the command socket: an entrypoint
// declares the socket transport, or the package declares a command served over a socket.
func hostsAsCommand(m packagekit.Manifest) bool {
	for _, e := range m.Entrypoints {
		if e.Socket() {
			return true
		}
	}
	raw, ok := m.Metadata[CommandMetadataKey]
	if !ok {
		return false
	}
	var declared struct {
		Commands []struct {
			Transport string `json:"transport"`
		} `json:"commands"`
	}
	if json.Unmarshal(raw, &declared) != nil {
		return false
	}
	for _, c := range declared.Commands {
		if c.Transport == "socket" {
			return true
		}
	}
	return false
}

// Limits of a launch environment, which the engine enforces.
const (
	maxEnvironmentEntries = 256
	maxEnvironmentBytes   = 8192
)

// cleanEnvironment resolves repeated names (the last wins) and drops entries that are not
// NAME=value with a name, such as the per-drive entries Windows keeps in its environment block.
func cleanEnvironment(entries []string) ([]string, error) {
	index := map[string]int{}
	out := make([]string, 0, len(entries))
	for _, entry := range entries {
		name, _, ok := strings.Cut(entry, "=")
		if !ok || name == "" {
			continue
		}
		if len(entry) > maxEnvironmentBytes {
			return nil, fmt.Errorf("graphcall: environment variable %s is longer than %d bytes", name, maxEnvironmentBytes)
		}
		if at, seen := index[name]; seen {
			out[at] = entry
			continue
		}
		index[name] = len(out)
		out = append(out, entry)
	}
	if len(out) > maxEnvironmentEntries {
		return nil, fmt.Errorf("graphcall: the environment has %d variables, at most %d are passed", len(out), maxEnvironmentEntries)
	}
	return out, nil
}

// commandEnvironment is a command guest's environment: the base, minus any EXT_COMMAND_ entry,
// plus the package's identity. The graph adds the address and token.
func commandEnvironment(m packagekit.Manifest, base []string) ([]string, error) {
	if base == nil {
		base = os.Environ()
	}
	kept := make([]string, 0, len(base)+3)
	for _, entry := range base {
		if !strings.HasPrefix(entry, "EXT_COMMAND_") {
			kept = append(kept, entry)
		}
	}
	identity := m.Descriptor.Identity
	kept = append(kept, "EXT_COMMAND_ID="+identity.ID, "EXT_COMMAND_REVISION="+identity.Revision, "EXT_COMMAND_VERSION="+identity.Version)
	return cleanEnvironment(kept)
}
