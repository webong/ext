package pkgcmd

import (
	"context"
	"encoding/json"
	"fmt"
	"os"

	plugin "github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/store"
)

// routeReverse lets a command guest call the packages its manifest requires
// (docs/adr-ext-command.md): each reverse call goes to the provider that the
// store's package plan binds to the matching requirement, opened as its own
// short-lived guest. Nothing is chosen by package name, a call the manifest does
// not require is refused, and in a store with trust (trust != nil) the consumer's
// providers must be approved at the time of the call. A provider's own reverse
// calls are routed the same way. It returns nil, offering no services, when the
// consumer declares no reverse calls.
func routeReverse(s *store.Store, trust *Trust, consumer store.Installed) *plugin.ReverseOptions {
	if len(consumer.Manifest.Descriptor.Reverse) == 0 {
		return nil
	}
	return &plugin.ReverseOptions{
		Authorize: func(_ context.Context, request plugin.Request) error {
			if !requires(consumer, request.Contract, request.Operation) {
				return plugin.ErrDenied
			}
			return nil
		},
		Handle: func(ctx context.Context, request plugin.Request) (json.RawMessage, error) {
			provider, err := boundProvider(s, trust, consumer, request.Contract, request.Operation)
			if err != nil {
				return nil, &plugin.RemoteError{Code: "unavailable", Message: fmt.Sprintf("%s.%s: %v", request.Contract.Name, request.Operation, err)}
			}
			// The provider serves a call, not a terminal: its stdout must not mix
			// into the consumer's output, so both of its streams go to stderr.
			guest, err := openSocket(ctx, provider, socketLaunch{stdout: os.Stderr, stderr: os.Stderr, reverse: routeReverse(s, trust, provider)})
			if err != nil {
				return nil, &plugin.RemoteError{Code: "unavailable", Message: fmt.Sprintf("%s: %v", provider.Name(), err)}
			}
			defer guest.close()
			return guest.session.Call(ctx, request.Contract, request.Operation, request.Payload)
		},
	}
}

func requires(consumer store.Installed, contract plugin.ContractRef, operation string) bool {
	for _, dependency := range consumer.Manifest.Requires {
		if dependency.Contract == contract && dependency.Operation == operation {
			return true
		}
	}
	return false
}

// boundProvider resolves the store's package plan and returns the verified
// provider bound to consumer's requirement for contract and operation.
func boundProvider(s *store.Store, trust *Trust, consumer store.Installed, contract plugin.ContractRef, operation string) (store.Installed, error) {
	m := Manager{Store: s, Trust: trust}
	if trust != nil {
		if err := m.CheckInvocation(consumer.Name()); err != nil {
			return store.Installed{}, err
		}
	}
	report, err := m.resolvePlan("", "")
	if err != nil {
		return store.Installed{}, err
	}
	if report.Status != "ok" {
		return store.Installed{}, fmt.Errorf("unresolved package dependencies (%s); run ext package plan", report.Status)
	}
	for _, binding := range report.Plan.Bindings {
		if binding.Consumer.ID != consumer.Name() || binding.Requirement.Contract != contract || binding.Requirement.Operation != operation {
			continue
		}
		provider, err := s.Load(binding.Provider.ID)
		if err != nil {
			return store.Installed{}, err
		}
		if provider.Manifest.Descriptor.Identity != binding.Provider {
			return store.Installed{}, fmt.Errorf("package %s changed after planning", binding.Provider.ID)
		}
		if err := provider.Verify(); err != nil {
			return store.Installed{}, err
		}
		return provider, nil
	}
	return store.Installed{}, fmt.Errorf("no package provides it")
}
