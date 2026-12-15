package adapter

import (
	"context"
	"fmt"
	"os"
	"os/exec"
	"strings"

	pledge "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
)

type Invocation struct {
	Operation   string
	Selection   string
	Arguments   []string
	Values      map[string]string
	Profile     string
	Project     string
	Command     string
	RealCommand string
}

func (a *Adapter) Command(invocation Invocation) (*exec.Cmd, error) {
	return a.command(nil, invocation)
}

// CommandContext prepares an adapter invocation whose process is cancelled
// when ctx is done. A nil context retains Command's behavior.
func (a *Adapter) CommandContext(ctx context.Context, invocation Invocation) (*exec.Cmd, error) {
	return a.command(ctx, invocation)
}

func (a *Adapter) command(ctx context.Context, invocation Invocation) (*exec.Cmd, error) {
	if a.Declarative() {
		return nil, fmt.Errorf("adapter %s is declarative and has no executable", a.Manifest.Name)
	}
	if !a.HasCapability(invocation.Operation) {
		return nil, fmt.Errorf("adapter %s does not support %s", a.Manifest.Name, invocation.Operation)
	}
	// A computer endpoint is addressed without a selection; every other adapter is given one,
	// empty or not.
	var selection *string
	if invocation.Selection != "" || !a.IsComputerEndpoint() {
		selection = &invocation.Selection
	}
	// The adapter contract's arguments and environment are the engine's (adapter_invocation).
	prepared, err := pledge.PrepareAdapter(pledge.AdapterCall{
		Executable: a.ExecutablePath(), ID: a.Manifest.Name, Version: a.Manifest.APIVersion,
		Operation: invocation.Operation, Environment: environment(),
		Adapter: pledge.AdapterRequest{Selection: selection, Arguments: invocation.Arguments, Values: invocation.Values,
			Command: invocation.Command, RealCommand: invocation.RealCommand, Project: invocation.Project,
			Profile: invocation.Profile},
	})
	if err != nil {
		return nil, fmt.Errorf("adapter %s: %w", a.Manifest.Name, err)
	}
	return adapterCommandContext(ctx, prepared.Program, prepared.Arguments, prepared.Environment), nil
}

// environment is this process's, without the entries Windows keeps for per-drive directories
// ("=C:=C:\\..."), which are no variables.
func environment() []string {
	var out []string
	for _, entry := range os.Environ() {
		if !strings.HasPrefix(entry, "=") {
			out = append(out, entry)
		}
	}
	return out
}
