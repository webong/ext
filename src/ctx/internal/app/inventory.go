package app

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"sort"
	"strings"
	"text/tabwriter"

	modpkg "github.com/webong/ext/pkg/ext-go/engine/plugin/host/adapter"
	"github.com/webong/ext/src/ctx/internal/config"
	systemgraph "github.com/webong/ext/src/ctx/internal/graphapi"
	"github.com/webong/ext/src/ctx/inventory"
	contract "github.com/webong/ext/src/ctx/system/service/inventory"
)

// inventoryAdapters returns the installed adapters that declare `inventory`, by name, with
// whether each may be run: trusted, of a runtime this host knows, and not declarative.
func inventoryAdapters() (map[string]*modpkg.Adapter, map[string]bool, error) {
	store := adapterStore()
	installed, err := store.List()
	if err != nil {
		return nil, nil, err
	}
	adapters := map[string]*modpkg.Adapter{}
	runnable := map[string]bool{}
	for _, candidate := range installed {
		if !candidate.HasCapability("inventory") {
			continue
		}
		name := candidate.Manifest.Name
		adapters[name] = candidate
		trusted, err := store.IsTrusted(candidate)
		runnable[name] = err == nil && trusted && candidate.IsKnownRuntime() && !candidate.Declarative()
	}
	return adapters, runnable, nil
}

// inventoryRunner runs an adapter's `inventory` operation through the same path as `observe`,
// with the contract's bound on output and time.
func inventoryRunner(resolver *config.Resolver, adapters map[string]*modpkg.Adapter) inventory.Runner {
	return func(ctx context.Context, name string) ([]byte, error) {
		candidate := adapters[name]
		if candidate == nil {
			return nil, codedError{"not_found", "no installed adapter " + name}
		}
		output := &capBuffer{limit: contract.MaxReportBytes}
		var failure boundedObservationBuffer
		code := invokeAdapter(resolver, candidate, "inventory", "", nil, "", output, &failure)
		switch {
		case output.overflow:
			return nil, codedError{"too_large", "inventory report exceeds its bound"}
		case code == 124:
			return nil, codedError{"timeout", "inventory timed out"}
		case code != 0:
			return nil, codedError{"io", fmt.Sprintf("inventory exited %d", code)}
		}
		return output.data, nil
	}
}

type codedError struct{ code, message string }

func (e codedError) Error() string    { return e.message }
func (e codedError) CodeName() string { return e.code }

// capBuffer keeps at most limit bytes and notes whether more were written. It never fails a
// write, so the adapter is not cut off mid-report by a broken pipe.
type capBuffer struct {
	data     []byte
	limit    int
	overflow bool
}

func (b *capBuffer) Write(p []byte) (int, error) {
	if len(b.data)+len(p) > b.limit {
		b.overflow = true
		return len(p), nil
	}
	b.data = append(b.data, p...)
	return len(p), nil
}

// scanInventory runs every runnable inventory adapter and publishes the outcomes in the graph.
func scanInventory(resolver *config.Resolver, system *systemgraph.Graph) ([]inventory.Result, error) {
	adapters, runnable, err := inventoryAdapters()
	if err != nil {
		return nil, err
	}
	var names []string
	for name := range adapters {
		if runnable[name] {
			names = append(names, name)
		}
	}
	sort.Strings(names)
	return inventory.Scan(context.Background(), system.Store, inventoryRunner(resolver, adapters), names, nil), nil
}

// inventoryCommand is `ctx inventory [--installer NAME] [--scope ID] [--json]`: what the graph
// holds from the last scans. It never runs an adapter; `ctx graph scan` does.
func inventoryCommand(args []string, stdout, stderr io.Writer) int {
	const usage = "ctx: inventory takes [--installer NAME] [--scope ID] [--json]"
	installer, scope, asJSON := "", "", false
	for index := 0; index < len(args); index++ {
		switch args[index] {
		case "--json":
			asJSON = true
		case "--installer", "--scope":
			if index+1 >= len(args) || args[index+1] == "" {
				fmt.Fprintln(stderr, usage)
				return 2
			}
			if args[index] == "--installer" {
				installer = args[index+1]
			} else {
				scope = args[index+1]
			}
			index++
		default:
			fmt.Fprintln(stderr, usage)
			return 2
		}
	}
	adapters, runnable, err := inventoryAdapters()
	if err != nil {
		return reportError(stderr, err)
	}
	var names []string
	for name := range adapters {
		if installer == "" || name == installer {
			names = append(names, name)
		}
	}
	if installer != "" && len(names) == 0 {
		return reportErrorCode(stderr, fmt.Errorf("no installed adapter %s declares inventory", installer), 2)
	}
	sort.Strings(names)
	system, err := systemgraph.Open(configHomePath())
	if err != nil {
		return reportError(stderr, err)
	}
	defer system.Close()
	type entry struct {
		inventory.View
		Trusted bool `json:"runnable"`
	}
	views := []entry{}
	for _, name := range names {
		view, err := inventory.Read(context.Background(), system.Store, name)
		if err != nil {
			return reportError(stderr, err)
		}
		if scope != "" {
			var kept []inventory.ScopeView
			for _, candidate := range view.Scopes {
				if candidate.ID == scope {
					kept = append(kept, candidate)
				}
			}
			view.Scopes = append([]inventory.ScopeView{}, kept...)
		}
		views = append(views, entry{View: view, Trusted: runnable[name]})
	}
	if asJSON {
		encoder := json.NewEncoder(stdout)
		encoder.SetIndent("", "  ")
		if err := encoder.Encode(map[string]any{"version": 1, "installers": views}); err != nil {
			return reportError(stderr, err)
		}
		return 0
	}
	if len(views) == 0 {
		fmt.Fprintln(stdout, "no installed adapter declares inventory")
		return 0
	}
	for index, view := range views {
		if index > 0 {
			fmt.Fprintln(stdout)
		}
		switch {
		case !view.Scanned && !view.Trusted:
			fmt.Fprintf(stdout, "%s: not scanned (adapter not trusted or not runnable here)\n", view.Installer)
			continue
		case !view.Scanned:
			fmt.Fprintf(stdout, "%s: not scanned yet (run ctx graph scan)\n", view.Installer)
			continue
		case view.LastRun.Status == inventory.StatusFailed:
			fmt.Fprintf(stdout, "%s: last scan failed at %s (%s); showing what earlier scans saw\n", view.Installer, view.LastRun.At, view.LastRun.Code)
		default:
			fmt.Fprintf(stdout, "%s: last scanned %s\n", view.Installer, view.LastRun.At)
		}
		table := tabwriter.NewWriter(stdout, 0, 2, 2, ' ', 0)
		for _, scope := range view.Scopes {
			coverage := scope.Coverage.State
			if scope.Coverage.Reason != "" {
				coverage += " (" + scope.Coverage.Reason + ")"
			}
			where := scope.Location
			if where == "" {
				where = scope.ID
			}
			fmt.Fprintf(table, "  scope %s\t%s\t%s\tobserved %s\t%d installed, %d instances\n", scope.ID, where, coverage, scope.ObservedAt, len(scope.Installations), len(scope.Instances))
			for _, item := range scope.Installations {
				source := ""
				if item.Provenance != nil {
					source = item.Provenance.Source
				}
				fmt.Fprintf(table, "    %s\t%s\t%s\t%s\n", item.Package, dash(item.Version), item.Kind, dash(source))
			}
			for _, item := range scope.Instances {
				fmt.Fprintf(table, "    %s\t%s\t%s\t%s\n", item.ID, item.State, item.Kind, dash(item.Installation))
			}
		}
		table.Flush()
	}
	return 0
}

func dash(value string) string {
	if strings.TrimSpace(value) == "" {
		return "-"
	}
	return value
}
