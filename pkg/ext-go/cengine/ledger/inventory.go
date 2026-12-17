package ledger

import (
	"context"
	"encoding/json"
)

// InventoryPlan validates version-1 inventory evidence in C and proposes a
// desired snapshot. Namespace and installer selection belong to the caller.
// A null report records a failed run without deleting any observations.
// Commit the result with Reconcile; recompute on a revision conflict.
func (s *NativeStore) InventoryPlan(ctx context.Context, namespace, installer string, prior Snapshot, report, run json.RawMessage) (Snapshot, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return Snapshot{}, ErrClosed
	}
	var result Snapshot
	err := call(ctx, s.library.api.Library(), "inventory_plan", map[string]any{"namespace": namespace, "installer": installer, "snapshot": prior, "report": report, "run": run}, &result)
	return result, err
}

// ValidateInventory checks inventory evidence against Ledger's canonical rules.
func (s *NativeStore) ValidateInventory(ctx context.Context, report json.RawMessage) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrClosed
	}
	var result json.RawMessage
	return call(ctx, s.library.api.Library(), "inventory_validate", map[string]any{"report": report}, &result)
}

// InventoryNamespace is the namespace of an installer's inventory, ext.inventory.<name> or, for
// a name the ledger does not take as it is, ext.inventory.x-<hash>, with the schema that
// registers it. C owns the rule so that every program reading or writing an installer's
// inventory agrees on it.
func (s *NativeStore) InventoryNamespace(ctx context.Context, installer string) (string, Schema, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return "", Schema{}, ErrClosed
	}
	var out struct {
		Namespace string `json:"namespace"`
		Schema    Schema `json:"schema"`
	}
	err := call(ctx, s.library.api.Library(), "inventory_namespace", map[string]any{"installer": installer}, &out)
	return out.Namespace, out.Schema, err
}

// InventoryRecord publishes one run of an installer's `inventory` to its namespace in C: it
// registers the namespace, reads it, plans what a valid report leaves behind and commits that
// with a revision check, planning once more if another writer moved the namespace. A null or
// absent report records a failed run, which changes no record. run is {status, code?, at}.
func (s *NativeStore) InventoryRecord(ctx context.Context, installer string, report, run json.RawMessage) error {
	if len(report) == 0 {
		report = json.RawMessage("null")
	}
	return s.call(ctx, "inventory_record", map[string]any{"installer": installer, "report": report, "run": run}, nil)
}

// InventoryView returns what the namespace holds for an installer, as C reads it: whether it
// was scanned, its last run, and each scope with its installations and instances.
func (s *NativeStore) InventoryView(ctx context.Context, installer string) (json.RawMessage, error) {
	var out json.RawMessage
	err := s.call(ctx, "inventory_view", map[string]any{"installer": installer}, &out)
	return out, err
}
