package ledger_test

import (
	"context"
	"encoding/json"
	"errors"
	"testing"

	ledger "github.com/webong/ext/pkg/ext-go/cengine/ledger"
)

func TestInventoryPlanLifetime(t *testing.T) {
	g := open(t)
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if _, err := g.Store.InventoryPlan(ctx, "test.inventory", "fixture", ledger.Snapshot{}, nil, nil); !errors.Is(err, context.Canceled) {
		t.Fatalf("cancellation: %v", err)
	}
	// A foreign namespace cannot be projected into this caller's namespace.
	prior := ledger.Snapshot{Namespace: "foreign", Vertices: []ledger.Vertex{}, Edges: []ledger.Edge{}}
	_, err := g.Store.InventoryPlan(context.Background(), "test.inventory", "fixture", prior, json.RawMessage(`null`), json.RawMessage(`{"status":"failed","at":"2026-12-03T12:00:00Z"}`))
	if ledger.Code(err) != "invalid" {
		t.Fatalf("namespace mismatch: %v", err)
	}
	if err = g.Close(); err != nil {
		t.Fatal(err)
	}
	if _, err = g.Store.InventoryPlan(context.Background(), "test.inventory", "fixture", prior, nil, nil); !errors.Is(err, ledger.ErrClosed) {
		t.Fatalf("closed: %v", err)
	}
}
