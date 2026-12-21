package ledger

import (
	"context"
	"encoding/json"
)

// ClaimsNamespace returns the ledger namespace of a claiming adapter
// (ext.capability.<name>, or ext.capability.x-<hash> when the name cannot
// appear directly in a namespace) and the schema that registers it.
func (s *NativeStore) ClaimsNamespace(ctx context.Context, adapter string) (string, Schema, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return "", Schema{}, ErrClosed
	}
	var out struct {
		Namespace string `json:"namespace"`
		Schema    Schema `json:"schema"`
	}
	err := call(ctx, s.library.api.Library(), "claims_namespace", map[string]any{"adapter": adapter}, &out)
	return out.Namespace, out.Schema, err
}

// ValidateClaims checks a version-1 capability claims report against Ledger's canonical rules.
func (s *NativeStore) ValidateClaims(ctx context.Context, report json.RawMessage) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrClosed
	}
	var result json.RawMessage
	return call(ctx, s.library.api.Library(), "claims_validate", map[string]any{"report": report}, &result)
}

// ClaimsPlan validates claims evidence in C and proposes a coverage-aware desired snapshot.
// A null report records a failed run without deleting any prior claims.
func (s *NativeStore) ClaimsPlan(ctx context.Context, namespace, adapter string, prior Snapshot, report, run json.RawMessage) (Snapshot, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return Snapshot{}, ErrClosed
	}
	if len(report) == 0 {
		report = json.RawMessage("null")
	}
	var result Snapshot
	err := call(ctx, s.library.api.Library(), "claims_plan", map[string]any{
		"namespace": namespace,
		"adapter":   adapter,
		"snapshot":  prior,
		"report":    report,
		"run":       run,
	}, &result)
	return result, err
}

func objectMap(raw json.RawMessage) (map[string]any, error) {
	if len(raw) == 0 {
		return map[string]any{}, nil
	}
	var m map[string]any
	if err := json.Unmarshal(raw, &m); err != nil || m == nil {
		return nil, ErrInvalid
	}
	return m, nil
}

// ResolveSelect runs Ledger's pure deterministic selection engine over supplied
// requirement, policy and claims inputs without touching the filesystem or store.
func (s *NativeStore) ResolveSelect(ctx context.Context, input json.RawMessage) (json.RawMessage, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return nil, ErrClosed
	}
	m, err := objectMap(input)
	if err != nil {
		return nil, err
	}
	var out json.RawMessage
	err = call(ctx, s.library.api.Library(), "resolve_select", m, &out)
	return out, err
}

// ClaimsRecord publishes one claiming adapter run to its ext.capability.<adapter> namespace.
// A null or absent report records a failed run and changes no claim.
func (s *NativeStore) ClaimsRecord(ctx context.Context, adapter string, report, run json.RawMessage) error {
	if len(report) == 0 {
		report = json.RawMessage("null")
	}
	return s.call(ctx, "claims_record", map[string]any{"adapter": adapter, "report": report, "run": run}, nil)
}

// ClaimsView returns what the ledger holds for one claiming adapter.
func (s *NativeStore) ClaimsView(ctx context.Context, adapter string) (json.RawMessage, error) {
	var out json.RawMessage
	err := s.call(ctx, "claims_view", map[string]any{"adapter": adapter}, &out)
	return out, err
}

// ResolveInventory reads all recorded inventory installations across every
// ext.inventory.* namespace, formatted as the version-1 input for claiming adapters.
func (s *NativeStore) ResolveInventory(ctx context.Context) (json.RawMessage, error) {
	var out json.RawMessage
	err := s.call(ctx, "resolve_inventory", map[string]any{}, &out)
	return out, err
}

// Resolve performs a read-only resolution of a capability requirement against
// all ext.inventory.* and ext.capability.* namespaces under host policy, with
// live binding path and program checks (unless verify_paths is false in input).
func (s *NativeStore) Resolve(ctx context.Context, input json.RawMessage) (json.RawMessage, error) {
	m, err := objectMap(input)
	if err != nil {
		return nil, err
	}
	var out json.RawMessage
	err = s.call(ctx, "resolve", m, &out)
	return out, err
}
