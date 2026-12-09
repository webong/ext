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
