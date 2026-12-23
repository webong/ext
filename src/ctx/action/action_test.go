package action

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/agenda"
	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/src/ctx/inventory"
	contract "github.com/webong/ext/src/ctx/system/service/action"
	inv "github.com/webong/ext/src/ctx/system/service/inventory"
)

type testAdapter struct {
	plan                     contract.Plan
	selection                Selection
	calls                    int
	installed, lost, partial bool
	storePath, effect        string
	crash                    bool
}

func (s *testAdapter) Selection() Selection { return s.selection }
func (s *testAdapter) Close() error         { return nil }
func (s *testAdapter) Call(ctx context.Context, phase string, data []byte) ([]byte, error) {
	switch phase {
	case "prepare":
		return json.Marshal(s.plan)
	case "execute":
		var input contract.Invocation
		if err := contract.Decode(data, &input); err != nil {
			return nil, err
		}
		if input.Source == nil {
			return nil, errors.New("missing pinned input")
		}
		b, err := os.ReadFile(input.Source.Path)
		if err != nil {
			return nil, err
		}
		sum := sha256.Sum256(b)
		if hex.EncodeToString(sum[:]) != input.Source.SHA256 {
			return nil, errors.New("wrong input")
		}
		s.calls++
		s.installed = true
		if s.effect != "" {
			if err := os.WriteFile(s.effect, []byte("installed"), 0600); err != nil {
				return nil, err
			}
		}
		if s.crash {
			os.Exit(77)
		}
		if s.lost {
			return nil, errors.New("connection interrupted after effect")
		}
		return json.Marshal(contract.Execution{APIVersion: contract.APIVersion, Outcome: "applied"})
	case "verify":
		if s.effect != "" {
			_, err := os.Stat(s.effect)
			s.installed = err == nil
		}
		coverage := "complete"
		if s.partial {
			coverage = "partial"
		}
		report := inv.Report{Version: 1, Scopes: []inv.Scope{{ID: s.plan.Intent.Scope, Kind: "environment", Coverage: inv.Coverage{State: coverage}, ObservedAt: time.Now().UTC().Format(time.RFC3339)}}}
		outcome := "not_satisfied"
		if s.installed {
			outcome = "satisfied"
			report.Installations = []inv.Installation{{ID: s.plan.Expected.ID, Scope: s.plan.Intent.Scope, Kind: "package", Package: s.plan.Intent.Package, Version: s.plan.Intent.Version}}
		}
		return json.Marshal(contract.Verification{APIVersion: contract.APIVersion, Outcome: outcome, Inventory: report})
	}
	return nil, errors.New("invalid phase")
}
func fixture(t *testing.T) (Host, *testAdapter, contract.Prepare) {
	t.Helper()
	ap, lp := os.Getenv("EXT_AGENDA_LIBRARY"), os.Getenv("EXT_LEDGER_LIBRARY")
	if ap == "" || lp == "" {
		t.Skip("requires EXT_AGENDA_LIBRARY and EXT_LEDGER_LIBRARY")
	}
	a, err := agenda.Open(ap)
	if err != nil {
		t.Fatal(err)
	}
	n, err := library.Open(lp)
	if err != nil {
		t.Fatal(err)
	}
	l, err := ledger.Bind(n)
	if err != nil {
		t.Fatal(err)
	}
	storePath := filepath.Join(t.TempDir(), "ledger")
	store, err := l.OpenStore(context.Background(), "file", storePath, ledger.Options{})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { store.Close() })
	source := filepath.Join(t.TempDir(), "demo.pkg")
	if err = os.WriteFile(source, []byte("pinned source"), 0600); err != nil {
		t.Fatal(err)
	}
	sum := sha256.Sum256([]byte("pinned source"))
	intent := contract.Intent{Action: "install", Scope: "test", Package: "demo", Version: "1", Source: &contract.Source{Path: source, SHA256: hex.EncodeToString(sum[:])}}
	adapter := &testAdapter{storePath: storePath, plan: contract.Plan{APIVersion: contract.APIVersion, Intent: intent, Summary: "Install demo", Precondition: "absent", Expected: contract.Expected{ID: "demo", Scope: "test", Package: "demo", Version: "1"}, Privilege: "none"}, selection: Selection{Installer: "test", Identity: pledge.Identity{ID: "test", Revision: "1"}, Digests: map[string]string{"test": strings.Repeat("a", 64)}}}
	return Host{Agenda: a, Store: store, Open: func(context.Context, string) (Session, error) { return adapter, nil }}, adapter, contract.Prepare{APIVersion: contract.APIVersion, Intent: intent}
}
func TestApprovedActionWorkflow(t *testing.T) {
	for _, lost := range []bool{false, true} {
		t.Run(map[bool]string{false: "normal", true: "interrupted"}[lost], func(t *testing.T) {
			h, s, request := fixture(t)
			ctx := context.Background()
			s.lost = lost
			prior := inv.Report{Version: 1, Scopes: []inv.Scope{{ID: "other", Kind: "environment", Coverage: inv.Coverage{State: "complete"}, ObservedAt: time.Now().UTC().Format(time.RFC3339)}}, Installations: []inv.Installation{{ID: "keep", Scope: "other", Kind: "package", Package: "keep", Version: "1"}}}
			if err := inventory.Publish(ctx, h.Store, "test", prior, time.Now().UTC()); err != nil {
				t.Fatal(err)
			}
			p, err := h.Plan(ctx, "test", request)
			if err != nil {
				t.Fatal(err)
			}
			if err = h.Execute(ctx, p.Proposal.Run, false); err == nil {
				t.Fatal("unapproved execution")
			}
			if err = h.Approve(ctx, p.Proposal.Run, "wrong"); err == nil {
				t.Fatal("wrong approval")
			}
			if err = h.Approve(ctx, p.Proposal.Run, p.Digest); err != nil {
				t.Fatal(err)
			}
			err = h.Execute(ctx, p.Proposal.Run, false)
			if lost {
				if !errors.Is(err, ErrBlocked) {
					t.Fatalf("want unknown: %v", err)
				}
			} else if err != nil {
				t.Fatal(err)
			}
			for range 2 {
				if err = h.Execute(ctx, p.Proposal.Run, true); err != nil {
					t.Fatal(err)
				}
			}
			if s.calls != 1 {
				t.Fatalf("executed %d times", s.calls)
			}
			status, err := h.Status(ctx, p.Proposal.Run)
			if err != nil || status["state"] != "completed" {
				t.Fatalf("status %v: %v", status, err)
			}
			view, err := inventory.Read(ctx, h.Store, "test")
			if err != nil || len(view.Scopes) != 2 || len(view.Scopes[0].Installations) != 1 || len(view.Scopes[1].Installations) != 1 {
				t.Fatalf("missing inventory: %+v %v", view, err)
			}
		})
	}
}
func TestApprovedActionRefusesChangedEvidence(t *testing.T) {
	for _, change := range []string{"source", "closure", "precondition", "partial", "absent", "elevation"} {
		t.Run(change, func(t *testing.T) {
			h, s, request := fixture(t)
			ctx := context.Background()
			if change == "elevation" {
				s.plan.Privilege = "elevated"
				if _, err := h.Plan(ctx, "test", request); err == nil {
					t.Fatal("elevation accepted")
				}
				return
			}
			prior := inv.Report{Version: 1, Scopes: []inv.Scope{{ID: "test", Kind: "environment", Coverage: inv.Coverage{State: "complete"}, ObservedAt: time.Now().UTC().Format(time.RFC3339)}}, Installations: []inv.Installation{{ID: "keep", Scope: "test", Kind: "package", Package: "keep", Version: "1"}}}
			if err := inventory.Publish(ctx, h.Store, "test", prior, time.Now().UTC()); err != nil {
				t.Fatal(err)
			}
			p, err := h.Plan(ctx, "test", request)
			if err != nil {
				t.Fatal(err)
			}
			if err = h.Approve(ctx, p.Proposal.Run, p.Digest); err != nil {
				t.Fatal(err)
			}
			switch change {
			case "source":
				os.WriteFile(request.Intent.Source.Path, []byte("changed"), 0600)
			case "closure":
				s.selection.Digests = map[string]string{"test": strings.Repeat("b", 64)}
			case "precondition":
				s.plan.Precondition = "changed"
			case "partial":
				s.partial = true
			case "absent":
				if err = h.claim(ctx, p.Proposal.Run, "execute"); err != nil {
					t.Fatal(err)
				}
			}
			err = h.Execute(ctx, p.Proposal.Run, change == "absent")
			if err == nil {
				t.Fatal("changed evidence accepted")
			}
			if change != "partial" && s.calls != 0 {
				t.Fatal("dispatched changed proposal")
			}
			view, err := inventory.Read(ctx, h.Store, "test")
			if err != nil {
				t.Fatal(err)
			}
			if !view.Scanned || len(view.Scopes) != 1 || len(view.Scopes[0].Installations) != 1 || view.Scopes[0].Installations[0].Package != "keep" {
				t.Fatal("unverified evidence changed earlier inventory")
			}
		})
	}
}

// A subprocess dies after its effect but before completing the durable claim.
func TestApprovedActionProcessRecovery(t *testing.T) {
	h, s, request := fixture(t)
	ctx := context.Background()
	p, err := h.Plan(ctx, "test", request)
	if err != nil {
		t.Fatal(err)
	}
	if err = h.Approve(ctx, p.Proposal.Run, p.Digest); err != nil {
		t.Fatal(err)
	}
	s.effect = filepath.Join(t.TempDir(), "effect")
	data, _ := json.Marshal(p.Proposal)
	exe, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	cmd := exec.Command(exe, "-test.run=^TestActionCrashChild$")
	cmd.Env = append(os.Environ(), "EXT_TEST_ACTION_CRASH=1", "EXT_TEST_ACTION_STORE="+s.storePath, "EXT_TEST_ACTION_PROPOSAL="+string(data), "EXT_TEST_ACTION_EFFECT="+s.effect)
	output, err := cmd.CombinedOutput()
	var exit *exec.ExitError
	if !errors.As(err, &exit) || exit.ExitCode() != 77 {
		t.Fatalf("expected process loss: %v %s", err, output)
	}
	work, err := h.work(ctx, p.Proposal.Run, "execute")
	if err != nil || work.Attributes["state"] != "claimed" {
		t.Fatalf("claim not durable: %+v %v", work, err)
	}
	before, err := os.Stat(s.effect)
	if err != nil {
		t.Fatal(err)
	}
	for range 2 {
		if err = h.Execute(ctx, p.Proposal.Run, true); err != nil {
			t.Fatal(err)
		}
	}
	after, err := os.Stat(s.effect)
	if err != nil {
		t.Fatal(err)
	}
	if s.calls != 0 || !os.SameFile(before, after) || !before.ModTime().Equal(after.ModTime()) {
		t.Fatal("recovery repeated effect")
	}
}
func TestActionCrashChild(t *testing.T) {
	if os.Getenv("EXT_TEST_ACTION_CRASH") != "1" {
		return
	}
	var p Proposal
	if err := json.Unmarshal([]byte(os.Getenv("EXT_TEST_ACTION_PROPOSAL")), &p); err != nil {
		t.Fatal(err)
	}
	a, err := agenda.Open(os.Getenv("EXT_AGENDA_LIBRARY"))
	if err != nil {
		t.Fatal(err)
	}
	native, err := library.Open(os.Getenv("EXT_LEDGER_LIBRARY"))
	if err != nil {
		t.Fatal(err)
	}
	l, err := ledger.Bind(native)
	if err != nil {
		t.Fatal(err)
	}
	store, err := l.OpenStore(context.Background(), "file", os.Getenv("EXT_TEST_ACTION_STORE"), ledger.Options{})
	if err != nil {
		t.Fatal(err)
	}
	s := &testAdapter{plan: p.Plan, selection: p.Adapter, crash: true, effect: os.Getenv("EXT_TEST_ACTION_EFFECT")}
	h := Host{Agenda: a, Store: store, Open: func(context.Context, string) (Session, error) { return s, nil }}
	if err = h.Execute(context.Background(), p.Run, false); err != nil {
		t.Fatal(err)
	}
	t.Fatal("did not interrupt execution")
}

// Existing approvals remain valid across the move to C, including Go's JSON
// escaping, optional identity version, map ordering and exact uint64 values.
func TestNativeProposalDigestCompatibility(t *testing.T) {
	h, s, _ := fixture(t)
	// Remove and run carry no source, run carries args, and update a source.
	plans := []contract.Plan{s.plan}
	for _, change := range []func(*contract.Intent){
		func(i *contract.Intent) { i.Action, i.Source = contract.Remove, nil },
		func(i *contract.Intent) { i.Action, i.Source, i.Args = contract.Run, nil, []string{"<a>", "b&c"} },
		func(i *contract.Intent) { i.Action = contract.Update },
	} {
		plan := s.plan
		change(&plan.Intent)
		plans = append(plans, plan)
	}
	for _, plan := range plans {
		for _, value := range []string{"plain", "<>&\u2028\u2029é", "quote\" slash\\ tab\t\x1b"} {
			for _, version := range []string{"", "1.2.3"} {
				p := Proposal{Run: strings.Repeat("a", 32), Adapter: s.selection, InventoryRevision: ^uint64(0), Plan: plan}
				p.Plan.Summary = value
				p.Adapter.Identity.Version = version
				p.Adapter.Digests = map[string]string{"z": strings.Repeat("b", 64), "a<é": strings.Repeat("a", 64)}
				got, err := h.Agenda.Action("action_proposal", map[string]any{"proposal": p})
				if err != nil {
					t.Fatal(err)
				}
				if got.Digest != Digest(p) {
					t.Fatalf("digest mismatch for %s %q / %q: C %s Go %s", plan.Intent.Action, value, version, got.Digest, Digest(p))
				}
			}
		}
	}
}
