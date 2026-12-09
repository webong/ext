// Package agenda binds the C workflow evaluator through its described library
// interface. The application commits the proposed transactions and dispatches
// work.
package agenda

import (
	"encoding/json"
	"errors"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

const (
	prefix     = "ext_agenda"
	abiVersion = 1
)

// Library is a bound Agenda evaluator.
type Library struct{ api *library.Described }

// Open loads and binds the Agenda shared library at path.
func Open(path string) (*Library, error) {
	native, err := library.Open(path)
	if err != nil {
		return nil, err
	}
	return Bind(native)
}

// Bind binds an explicitly supplied native library.
func Bind(native *library.Library) (*Library, error) {
	if native == nil {
		return nil, errors.New("agenda: native library is required")
	}
	api, err := library.BindInterface(native, prefix, abiVersion)
	if err != nil {
		return nil, err
	}
	return BindInterface(api)
}

// BindInterface binds Agenda's described ABI through an explicit driver.
func BindInterface(api *library.Interface) (*Library, error) {
	if api == nil || api.Prefix() != prefix {
		return nil, errors.New("agenda: ext_agenda interface required")
	}
	d, err := library.Describe(api)
	if err != nil {
		return nil, err
	}
	if d.Description.ABIVersion != abiVersion {
		return nil, errors.New("agenda: unsupported described ABI")
	}
	return &Library{api: d}, nil
}

// Objects exposes the complete described C API.
func (l *Library) Objects() *library.Described { return l.api }

// Schema returns the workflow schema JSON for registration with Ledger.
func (l *Library) Schema() (json.RawMessage, error) {
	return library.Call[json.RawMessage](l.api.Library(), "schema", nil)
}

// TransitionResult preserves Agenda's graph transaction and invocation JSON.
type TransitionResult struct {
	// Transaction is JSON null when Agenda acknowledges an accepted event.
	Transaction json.RawMessage `json:"transaction"`
	// Invocation is present when the host has more information to act on.
	Invocation json.RawMessage `json:"invocation,omitempty"`
}

// Transition evaluates an event against a Ledger snapshot and proposes a
// revision-checked transaction. The host applies the transaction and checks
// the commit before dispatching new work.
func (l *Library) Transition(snapshot json.RawMessage, event any) (TransitionResult, error) {
	input := struct {
		Snapshot json.RawMessage `json:"snapshot"`
		Event    any             `json:"event"`
	}{Snapshot: snapshot, Event: event}
	return library.Call[TransitionResult](l.api.Library(), "transition", input)
}

// ActionDecision is the result of an approved-action profile decision.
type ActionDecision struct {
	Digest           string `json:"digest,omitempty"`
	Next             string `json:"next,omitempty"`
	ResolveExecution bool   `json:"resolve_execution"`
}

// Action evaluates a stateless action_* or claim_dispatch operation in C.
// The host authenticates approval, supplies trusted snapshots, commits Ledger
// transactions, and invokes Plugin only after dispatch is admitted.
func (l *Library) Action(operation string, input any) (ActionDecision, error) {
	return library.Call[ActionDecision](l.api.Library(), operation, input)
}
