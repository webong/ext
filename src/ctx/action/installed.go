package action

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"time"

	"github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
	"github.com/webong/ext/pkg/ext-go/cgoengine/plugin/host/commandscope"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/adapter"
	"github.com/webong/ext/src/ctx/internal/adapterenv"
	"github.com/webong/ext/src/ctx/internal/adaptersnapshot"
	contract "github.com/webong/ext/src/ctx/system/service/action"
)

type actionSession struct {
	candidate *adapter.Adapter
	scope     *commandscope.Scope
	selection Selection
	project   string
}

// OpenInstalled reviews trust and snapshots the adapter's complete dependency closure.
// The caller owns the returned session and supplies the project working directory.
func OpenInstalled(ctx context.Context, store *adapter.Store, name, project string) (Session, error) {
	if store == nil {
		return nil, errors.New("installed adapter store required")
	}
	candidate, err := store.Load(name)
	if err != nil {
		return nil, err
	}
	if !candidate.HasRole("installer") || !candidate.HasCapability("action") || !candidate.HasCapability("inventory") {
		return nil, errors.New("adapter must declare action and inventory")
	}
	copied, scope, err := adaptersnapshot.Prepare(ctx, store, candidate)
	if err != nil {
		return nil, err
	}
	selection := Selection{Installer: name, Identity: copied.Package.Descriptor.Identity, Digests: map[string]string{}}
	needed := map[plugin.Identity]bool{selection.Identity: true}
	for changed := true; changed; {
		changed = false
		for _, b := range scope.Plan.Bindings {
			if needed[b.Consumer] && !needed[b.Provider] {
				needed[b.Provider] = true
				changed = true
			}
		}
	}
	for identity := range needed {
		p, e := scope.Load(identity)
		if e != nil {
			scope.Close()
			return nil, e
		}
		digest, e := plugin.DirectoryDigest(p.Directory)
		if e != nil {
			scope.Close()
			return nil, e
		}
		key, _ := json.Marshal(identity)
		selection.Digests[string(key)] = digest
	}
	return &actionSession{candidate: copied, scope: scope, selection: selection, project: project}, nil
}
func (s *actionSession) Selection() Selection { return s.selection }
func (s *actionSession) Close() error         { return s.scope.Close() }
func (s *actionSession) Call(ctx context.Context, phase string, input []byte) ([]byte, error) {
	if phase != "prepare" && phase != "execute" && phase != "verify" {
		return nil, contract.ErrInvalid
	}
	command, err := s.candidate.CommandContext(ctx, adapter.Invocation{Operation: "action", Arguments: []string{phase}, Project: s.project})
	if err != nil {
		return nil, err
	}
	command.Env = s.scope.WithEnvironment(adapterenv.Dependencies(adapterenv.Host(command.Env), s.candidate.Manifest.Dependencies), s.candidate.Package.Descriptor.Identity)
	output := &boundedOutput{limit: contract.MaxBytes}
	failure := &boundedOutput{limit: 4096}
	command.Stdin = bytes.NewReader(input)
	command.Stdout = output
	command.Stderr = failure
	command.WaitDelay = 2 * time.Second
	if err = command.Run(); err != nil {
		return nil, fmt.Errorf("adapter action %s: %w: %s", phase, err, failure.data)
	}
	if output.overflow {
		return nil, contract.ErrTooLarge
	}
	return output.data, nil
}

type boundedOutput struct {
	data     []byte
	limit    int
	overflow bool
}

func (b *boundedOutput) Write(p []byte) (int, error) {
	if len(b.data)+len(p) > b.limit {
		b.overflow = true
		return len(p), nil
	}
	b.data = append(b.data, p...)
	return len(p), nil
}
