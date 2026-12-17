//go:build ext_ledger_c2go && (darwin || linux) && (amd64 || arm64)

package ledger_test

import (
	"context"
	"encoding/json"
	"errors"
	native "github.com/webong/ext/pkg/ext-go/c2goengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/driver"
	model "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/ledger/ledgertest"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"os"
	"path/filepath"
	"reflect"
	"testing"
	"time"
)

func TestTranslatedLedgerConformance(t *testing.T) {
	l, err := native.Bind()
	if err != nil {
		t.Fatal(err)
	}
	b := ledgertest.Backend{Durable: true, Open: func(t testing.TB, dir string, o model.Options) model.Store {
		s, err := l.OpenStore(context.Background(), "file", dir, o)
		if err != nil {
			t.Fatal(err)
		}
		return s
	}}
	ledgertest.Run(t, b)
	ledgertest.RunBehaviour(t, b)
}

func TestTranslatedLedgerMemoryAndFingerprints(t *testing.T) {
	l, err := native.Bind()
	if err != nil {
		t.Fatal(err)
	}
	b := ledgertest.Backend{Open: func(t testing.TB, _ string, o model.Options) model.Store {
		s, err := l.OpenStore(context.Background(), "memory", "", o)
		if err != nil {
			t.Fatal(err)
		}
		return s
	}}
	ledgertest.RunBehaviour(t, b)
	ledgertest.RunFingerprints(t, func(tx model.Transaction) (json.RawMessage, string, error) {
		return l.CanonicalTransaction(context.Background(), tx)
	})
}

func TestTranslatedLedgerPeers(t *testing.T) {
	lib, err := native.Bind()
	if err != nil {
		t.Fatal(err)
	}
	ctx := context.Background()
	db, err := lib.OpenStore(ctx, "memory", "", model.Options{})
	if err != nil {
		t.Fatal(err)
	}
	defer db.Close()
	if err := db.PublishPeer(ctx, "host/peer", map[string]string{"endpoint": "one"}, time.Minute); err != nil {
		t.Fatal(err)
	}
	rows, err := db.Peers(ctx)
	if err != nil || len(rows) != 1 || rows[0].ID != "host/peer" {
		t.Fatalf("live peers = %+v, %v", rows, err)
	}
	if err := db.WithdrawPeer(ctx, "host/peer"); err != nil {
		t.Fatal(err)
	}
	rows, err = db.Peers(ctx)
	if err != nil || len(rows) != 0 {
		t.Fatalf("after withdrawal = %+v, %v", rows, err)
	}
}

func TestTranslatedLedgerUnsupported(t *testing.T) {
	l, err := native.Bind()
	if err != nil {
		t.Fatal(err)
	}
	check := func(err error) {
		t.Helper()
		var code *library.CodeError
		if !errors.As(err, &code) || code.Name != "unsupported" {
			t.Fatalf("want unsupported, got %v", err)
		}
	}
	check(l.Collect(context.Background(), "processes", nil, nil))
	s, err := l.Objects().Open("store", map[string]any{"backend": "memory"}, nil)
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	_, err = l.Objects().Open("recorder", map[string]any{"store": s.Handle(), "machine": true}, nil)
	check(err)
	_, err = l.Objects().Open("supervisor", map[string]any{"store": s.Handle(), "runtime_id": "fixture"}, nil)
	check(err)
}

func TestTranslatedLedgerRecorderFixtures(t *testing.T) {
	l, err := native.Bind()
	if err != nil {
		t.Fatal(err)
	}
	dir, err := ledgertest.Dir()
	if err != nil {
		t.Fatal(err)
	}
	data, err := os.ReadFile(filepath.Join(filepath.Dir(filepath.Dir(dir)), "recorder/v1/cases.json"))
	if err != nil {
		t.Fatal(err)
	}
	var fixtures struct {
		Cases []struct {
			Name        string
			Environment json.RawMessage
			Steps       []struct {
				Op     string
				Input  json.RawMessage
				Error  string
				Expect json.RawMessage
			}
		}
	}
	if err := json.Unmarshal(data, &fixtures); err != nil {
		t.Fatal(err)
	}
	if len(fixtures.Cases) == 0 {
		t.Fatal("no recorder cases")
	}
	for _, c := range fixtures.Cases {
		t.Run(c.Name, func(t *testing.T) {
			s, err := l.Objects().Open("store", map[string]any{"backend": "memory"}, nil)
			if err != nil {
				t.Fatal(err)
			}
			defer s.Close()
			r, err := l.Objects().Open("recorder", map[string]any{"store": s.Handle(), "environment": c.Environment}, nil)
			if err != nil {
				t.Fatal(err)
			}
			defer r.Close()
			for i, step := range c.Steps {
				var out json.RawMessage
				if step.Op == "snapshot" {
					err = s.Call("snapshot", map[string]any{"namespace": "ext.system"}, &out)
				} else {
					in := map[string]any{"operation": step.Op}
					if len(step.Input) > 0 {
						in["input"] = step.Input
					}
					err = r.Call("record", in, &out)
				}
				code := "ok"
				if err != nil {
					var c *library.CodeError
					if !errors.As(err, &c) {
						t.Fatal(err)
					}
					code = c.Name
				}
				want := step.Error
				if want == "" {
					want = "ok"
				}
				if code != want {
					t.Fatalf("step %d %s: %s, want %s", i, step.Op, code, want)
				}
				if len(step.Expect) > 0 && err == nil {
					var want, got any
					if err := json.Unmarshal(step.Expect, &want); err != nil {
						t.Fatal(err)
					}
					if err := json.Unmarshal(out, &got); err != nil {
						t.Fatal(err)
					}
					if !subset(want, got) {
						t.Fatalf("step %d %s: recorder output differs from canonical fixture", i, step.Op)
					}
				}
			}
		})
	}
}
func subset(want, got any) bool {
	switch w := want.(type) {
	case map[string]any:
		g, ok := got.(map[string]any)
		if !ok {
			return false
		}
		for k, v := range w {
			if !subset(v, g[k]) {
				return false
			}
		}
		return true
	case []any:
		g, ok := got.([]any)
		if !ok || len(w) != len(g) {
			return false
		}
		for i, v := range w {
			if !subset(v, g[i]) {
				return false
			}
		}
		return true
	default:
		return reflect.DeepEqual(want, got)
	}
}

func TestTranslatedInventoryPlan(t *testing.T) {
	lib, err := native.Bind()
	if err != nil {
		t.Fatal(err)
	}
	ctx := context.Background()
	store, err := lib.OpenStore(ctx, "memory", "", model.Options{})
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	const ns = "test.inventory"
	if err = store.Register(ctx, model.Schema{Namespace: ns, Version: "1", Kinds: []string{ns + "/installer", ns + "/scope"}}); err != nil {
		t.Fatal(err)
	}
	prior, err := store.Snapshot(ctx, ns)
	if err != nil {
		t.Fatal(err)
	}
	report := json.RawMessage(`{"version":1,"scopes":[{"id":"one","kind":"user","coverage":{"state":"complete"},"observed_at":"2026-12-03T12:00:00Z"}]}`)
	run := json.RawMessage(`{"status":"ok","at":"2026-12-03T12:00:00Z"}`)
	next, err := store.InventoryPlan(ctx, ns, "fixture", prior, report, run)
	if err != nil {
		t.Fatal(err)
	}
	if len(next.Vertices) != 2 || next.Revision != prior.Revision {
		t.Fatalf("bad plan: %+v", next)
	}
	if _, err = store.Reconcile(ctx, next); err != nil {
		t.Fatal(err)
	}
	stale := next
	prior, err = store.Snapshot(ctx, ns)
	if err != nil {
		t.Fatal(err)
	}
	next, err = store.InventoryPlan(ctx, ns, "fixture", prior, json.RawMessage(`null`), json.RawMessage(`{"status":"failed","code":"timeout","at":"2026-12-03T12:01:00Z"}`))
	if err != nil {
		t.Fatal(err)
	}
	if len(next.Vertices) != 2 {
		t.Fatal("failed run removed scope")
	}
	if _, err = store.Reconcile(ctx, stale); model.Code(err) != "changed" {
		t.Fatalf("stale plan accepted: %v", err)
	}
}

// TestDefaultChoosesTheTranslation checks that importing this package is how a program chooses
// c2go: with no shared library to find, cengine/ledger.Default opens a store through it.
func TestDefaultChoosesTheTranslation(t *testing.T) {
	t.Setenv("EXT_LEDGER_LIBRARY", "")
	t.Setenv(driver.Environment, "")
	if got := library.Registered("ext_ledger"); len(got) != 1 || got[0] != driver.C2Go {
		t.Fatalf("Registered(ext_ledger) = %v, want [c2go]", got)
	}
	l, err := model.Default()
	if err != nil {
		t.Fatal(err)
	}
	s, err := l.OpenStore(context.Background(), "memory", "", model.Options{})
	if err != nil {
		t.Fatal(err)
	}
	if err := s.Close(); err != nil {
		t.Fatal(err)
	}
	t.Setenv(driver.Environment, "cgo")
	if _, err := model.Default(); err == nil {
		t.Fatal("EXT_ENGINE=cgo in a program without the cgo driver bound anyway")
	}
}
