// An embedded host keeps an inventory without the ext CLI. It runs installer executables
// itself, the way an application would run the installers it manages, and uses the same
// library CTX uses (src/ctx/inventory) to check each report and keep it in its own ledger.
//
//	EXT_LEDGER_LIBRARY=/path/to/libext_ledger.dylib go run ./examples/inventory/go/embedded-host NAME=PATH...
//
// Each argument names an installer and the executable that answers `inventory`.
package main

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"os/exec"
	"sort"
	"strings"

	native "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/src/ctx/inventory"
	contract "github.com/webong/ext/src/ctx/system/service/inventory"
)

func main() {
	if err := run(context.Background(), os.Getenv("EXT_LEDGER_LIBRARY"), os.Args[1:], os.Stdout); err != nil {
		fmt.Fprintln(os.Stderr, "embedded-host:", err)
		os.Exit(1)
	}
}

func run(ctx context.Context, libraryPath string, args []string, stdout io.Writer) error {
	installers := map[string]string{}
	for _, arg := range args {
		name, path, ok := strings.Cut(arg, "=")
		if !ok || name == "" || path == "" {
			return fmt.Errorf("argument %q is not NAME=PATH", arg)
		}
		installers[name] = path
	}
	lib, err := library.Open(libraryPath)
	if err != nil {
		return fmt.Errorf("open the ledger library (set EXT_LEDGER_LIBRARY): %w", err)
	}
	bound, err := native.Bind(lib)
	if err != nil {
		return err
	}
	store, err := bound.OpenStore(ctx, "memory", "", native.Options{})
	if err != nil {
		return err
	}
	defer store.Close()

	// The host's own runner: the executable, its output capped at the contract's bound.
	runner := func(ctx context.Context, name string) ([]byte, error) {
		command := exec.CommandContext(ctx, installers[name], "inventory")
		output, err := command.Output()
		if len(output) > contract.MaxReportBytes {
			return nil, fmt.Errorf("report over %d bytes", contract.MaxReportBytes)
		}
		return output, err
	}
	names := make([]string, 0, len(installers))
	for name := range installers {
		names = append(names, name)
	}
	sort.Strings(names)
	for _, result := range inventory.Scan(ctx, store, runner, names, nil) {
		if result.Err != nil {
			return fmt.Errorf("%s: %w", result.Installer, result.Err)
		}
	}
	views := []inventory.View{}
	for _, name := range names {
		view, err := inventory.Read(ctx, store, name)
		if err != nil {
			return err
		}
		views = append(views, view)
	}
	encoder := json.NewEncoder(stdout)
	encoder.SetIndent("", "  ")
	return encoder.Encode(map[string]any{"version": 1, "installers": views})
}
