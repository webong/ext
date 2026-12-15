// Package adapter is CTN's view of the adapters installed for this user: the ext.adapter packages
// of the shared store, with the little of their metadata CTN chooses by (runtime, supports and
// engine). The store, digests, trust records and the adapter contract's arguments and environment
// are lib/pledge's, reached through pkg/ext-go/cgoengine/pledge, so a decision made through ext or
// another product is the same one here.
package adapter

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"

	pledge "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/host/store"
	hosthome "github.com/webong/ext/pkg/ext-go/engine/plugin/host/home"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/storelayout"
	hosttrust "github.com/webong/ext/pkg/ext-go/engine/plugin/host/trust"
)

const (
	contract = "ext.adapter"
	version  = "2.0"
	protocol = contract + "/" + version
	// trustScope is where an adapter's trust is recorded: the contract it serves, as
	// `ext package trust` writes it.
	trustScope = protocol
	// metadataKey is the adapter metadata object of docs/adapter-api.md.
	metadataKey = "ctx.adapter/v1"
)

// Adapter is one installed adapter.
type Adapter struct {
	Name         string
	Runtime      string
	Capabilities []string // the operations of its ext.adapter contract
	Supports     []string
	Engine       []string
	Directory    string
	// computer is whether it is a computer endpoint: one addressed without a selection.
	computer bool
}

// HasCapability reports whether the adapter serves the operation.
func (a *Adapter) HasCapability(operation string) bool { return contains(a.Capabilities, operation) }

// HasEngine reports whether the adapter declares the engine, such as "evaluator".
func (a *Adapter) HasEngine(engine string) bool { return contains(a.Engine, engine) }

// Store is the user's installed adapters and the trust recorded for them.
type Store struct {
	Home, TrustFile string
}

// Open is the shared store: EXT_ADAPTER_HOME, then EXT_HOME, then the user's default.
func Open() *Store {
	home := hosthome.Adapters()
	trust := "package-trust.json"
	if os.Getenv("EXT_ADAPTER_HOME") == "" {
		trust = ".package-trust.json"
	}
	return &Store{Home: home, TrustFile: filepath.Join(home, trust)}
}

func (s *Store) packages() (*store.Store, error) {
	return store.NewWithLayout(s.Home, store.Limits{}, storelayout.Ext())
}

// List is every installed ext.adapter package that loads, sorted by name.
func (s *Store) List() ([]*Adapter, error) {
	if _, err := os.Stat(s.Home); errors.Is(err, os.ErrNotExist) {
		return nil, nil
	}
	packages, err := s.packages()
	if err != nil {
		return nil, err
	}
	installed, err := packages.List()
	if err != nil {
		return nil, err
	}
	var out []*Adapter
	for _, p := range installed {
		if a, ok := adapterOf(p); ok {
			out = append(out, a)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Name < out[j].Name })
	return out, nil
}

func adapterOf(p store.Installed) (*Adapter, bool) {
	a := &Adapter{Name: p.Manifest.Descriptor.Identity.ID, Directory: p.Directory}
	served := false
	for _, c := range p.Manifest.Descriptor.Contracts {
		if c.Name == contract && c.Version == version {
			served = true
			for _, op := range c.Operations {
				a.Capabilities = append(a.Capabilities, op.Name)
			}
		}
	}
	if !served {
		return nil, false
	}
	if raw, ok := p.Manifest.Metadata[metadataKey]; ok {
		var meta struct {
			Runtime              string   `json:"runtime"`
			Supports             []string `json:"supports"`
			Engine               []string `json:"engine"`
			ComputerCommands     []string `json:"computer_commands"`
			ComputerCapabilities []string `json:"computer_capabilities"`
		}
		if json.Unmarshal(raw, &meta) != nil {
			return nil, false
		}
		a.Runtime, a.Supports, a.Engine = meta.Runtime, meta.Supports, meta.Engine
		a.computer = len(meta.ComputerCommands) > 0 || len(meta.ComputerCapabilities) > 0
	}
	return a, true
}

// TrustState compares the adapter's content with the digest recorded when it was trusted.
func (s *Store) TrustState(a *Adapter) (hosttrust.State, error) {
	digest, err := pledge.DirectoryDigest(a.Directory)
	if err != nil {
		return hosttrust.Untrusted, err
	}
	return pledge.TrustStateOf(s.TrustFile, trustScope, a.Name, digest)
}

// Command lays out one invocation of a trusted adapter, as the adapter contract gives it: the
// reviewed package's entrypoint for this platform, its arguments and its environment. A computer
// endpoint is given the selection only when there is one. An adapter that is not trusted, or has
// changed since, has none.
func (s *Store) Command(a *Adapter, operation, selection string, arguments []string) (pledge.AdapterCommand, error) {
	if !a.HasCapability(operation) {
		return pledge.AdapterCommand{}, fmt.Errorf("adapter %s does not support %s", a.Name, operation)
	}
	digest, err := pledge.DirectoryDigest(a.Directory)
	if err != nil {
		return pledge.AdapterCommand{}, err
	}
	state, err := pledge.TrustStateOf(s.TrustFile, trustScope, a.Name, digest)
	if err != nil {
		return pledge.AdapterCommand{}, err
	}
	if state != hosttrust.Trusted {
		return pledge.AdapterCommand{}, fmt.Errorf("adapter %s is not trusted or changed; run ext package trust %s after reviewing it", a.Name, a.Name)
	}
	packages, err := s.packages()
	if err != nil {
		return pledge.AdapterCommand{}, err
	}
	entry, err := packages.ResolveEntrypoint(a.Name, contract, version, protocol, digest)
	if err != nil {
		return pledge.AdapterCommand{}, err
	}
	var chosen *string
	if selection != "" || !a.computer {
		chosen = &selection
	}
	var environment []string
	for _, e := range os.Environ() {
		if !strings.HasPrefix(e, "=") { // Windows keeps per-drive directories as "=C:=..."
			environment = append(environment, e)
		}
	}
	return pledge.PrepareAdapter(pledge.AdapterCall{Executable: entry.Path, ID: a.Name, Version: version,
		Operation: operation, Environment: environment,
		Adapter: pledge.AdapterRequest{Selection: chosen, Arguments: arguments}})
}

// KnownRuntime reports whether the runtime is one an Ext host gives meaning to.
func KnownRuntime(name string) bool {
	return name == "computer" || name == "manager" || name == "browser"
}

func contains(values []string, wanted string) bool {
	for _, v := range values {
		if v == wanted {
			return true
		}
	}
	return false
}

