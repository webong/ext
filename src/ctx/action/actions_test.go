package action

import (
	"context"
	"encoding/json"
	"errors"
	"slices"
	"strings"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/src/ctx/inventory"
	contract "github.com/webong/ext/src/ctx/system/service/action"
	inv "github.com/webong/ext/src/ctx/system/service/inventory"
)

// stateAdapter holds one installation that remove takes away and run leaves in
// place. It refuses a source for either, as the action profile does.
type stateAdapter struct {
	plan      contract.Plan
	installed bool
	calls     int
	args      []string
	exitCode  int64
	noEffect  bool
	// reply replaces the prepare response when set.
	reply []byte
}

func (s *stateAdapter) Selection() Selection {
	return Selection{Installer: "test", Identity: pledge.Identity{ID: "test", Revision: "1"}, Digests: map[string]string{"test": strings.Repeat("a", 64)}}
}
func (s *stateAdapter) Close() error { return nil }
func (s *stateAdapter) Call(_ context.Context, phase string, data []byte) ([]byte, error) {
	switch phase {
	case "prepare":
		if s.reply != nil {
			return s.reply, nil
		}
		return json.Marshal(preparedFrom(s.plan))
	case "execute":
		var input contract.Request
		if err := contract.Decode(data, &input); err != nil {
			return nil, err
		}
		if input.Data.Source != nil {
			return nil, errors.New("remove and run take no source")
		}
		s.calls++
		result := executed("applied", nil)
		switch input.Data.Action {
		case contract.Remove:
			s.installed = s.noEffect
		case contract.Run:
			s.args = input.Data.Args
			result = executed("applied", &s.exitCode)
		}
		return json.Marshal(result)
	case "verify":
		report := inv.Report{Version: 1, Scopes: []inv.Scope{{ID: s.plan.Intent.Scope, Kind: "environment", Coverage: inv.Coverage{State: "complete"}, ObservedAt: time.Now().UTC().Format(time.RFC3339)}}}
		if s.installed {
			report.Installations = []inv.Installation{{ID: s.plan.Expected.ID, Scope: s.plan.Intent.Scope, Kind: "package", Package: s.plan.Intent.Package, Version: s.plan.Intent.Version}}
		}
		// The adapter reports the target state; the host decides what it proves.
		outcome := "satisfied"
		if s.installed == (s.plan.Intent.Action == contract.Remove) {
			outcome = "not_satisfied"
		}
		return json.Marshal(verified(outcome, report))
	}
	return nil, errors.New("invalid phase")
}

func stateFixture(t *testing.T, intent contract.Intent) (Host, *stateAdapter) {
	h, _, _ := fixture(t)
	s := &stateAdapter{installed: true, plan: contract.Plan{APIVersion: contract.APIVersion, Intent: intent, Summary: intent.Action + " demo", Precondition: "present:1", Expected: contract.Expected{ID: "demo", Scope: "test", Package: "demo", Version: "1"}, Privilege: "none"}}
	h.Open = func(context.Context, string) (Session, error) { return s, nil }
	// The installation the action starts from, as an earlier scan recorded it.
	prior := inv.Report{Version: 1, Scopes: []inv.Scope{{ID: "test", Kind: "environment", Coverage: inv.Coverage{State: "complete"}, ObservedAt: time.Now().UTC().Format(time.RFC3339)}}, Installations: []inv.Installation{{ID: "demo", Scope: "test", Kind: "package", Package: "demo", Version: "1"}}}
	if err := inventory.Publish(context.Background(), h.Store, "test", prior, time.Now().UTC()); err != nil {
		t.Fatal(err)
	}
	return h, s
}

func approveAndExecute(t *testing.T, h Host, intent contract.Intent) string {
	t.Helper()
	ctx := context.Background()
	p, err := h.Plan(ctx, "test", contract.PrepareRequest(intent))
	if err != nil {
		t.Fatal(err)
	}
	if err = h.Approve(ctx, p.Proposal.Run, p.Digest); err != nil {
		t.Fatal(err)
	}
	if err = h.Execute(ctx, p.Proposal.Run, false); err != nil {
		t.Fatal(err)
	}
	// Resuming a finished run verifies again and never executes again.
	if err = h.Execute(ctx, p.Proposal.Run, true); err != nil {
		t.Fatal(err)
	}
	return p.Proposal.Run
}

func installations(t *testing.T, h Host) int {
	t.Helper()
	view, err := inventory.Read(context.Background(), h.Store, "test")
	if err != nil || len(view.Scopes) != 1 {
		t.Fatalf("inventory %+v: %v", view, err)
	}
	return len(view.Scopes[0].Installations)
}

func TestApprovedRemove(t *testing.T) {
	intent := contract.Intent{Action: contract.Remove, Scope: "test", Package: "demo", Version: "1"}
	h, s := stateFixture(t, intent)
	if installations(t, h) != 1 {
		t.Fatal("prior installation not recorded")
	}
	approveAndExecute(t, h, intent)
	if s.calls != 1 || s.installed {
		t.Fatalf("executed %d times, installed %v", s.calls, s.installed)
	}
	// The verified report is published, so the inventory no longer lists it.
	if n := installations(t, h); n != 0 {
		t.Fatalf("removed installation still listed (%d)", n)
	}
}

func TestRemoveNotProvenWhileInstalled(t *testing.T) {
	intent := contract.Intent{Action: contract.Remove, Scope: "test", Package: "demo", Version: "1"}
	h, s := stateFixture(t, intent)
	ctx := context.Background()
	p, err := h.Plan(ctx, "test", contract.PrepareRequest(intent))
	if err != nil {
		t.Fatal(err)
	}
	if err = h.Approve(ctx, p.Proposal.Run, p.Digest); err != nil {
		t.Fatal(err)
	}
	// The adapter reports applied but the installation remains.
	s.noEffect = true
	err = h.Execute(ctx, p.Proposal.Run, false)
	if !errors.Is(err, ErrBlocked) {
		t.Fatalf("want blocked: %v", err)
	}
	if err = h.Execute(ctx, p.Proposal.Run, true); !errors.Is(err, ErrBlocked) || s.calls != 1 {
		t.Fatalf("resume must not execute again (%d): %v", s.calls, err)
	}
}

func TestApprovedRun(t *testing.T) {
	intent := contract.Intent{Action: contract.Run, Scope: "test", Package: "demo", Version: "1", Args: []string{"--check", "a b; c"}}
	h, s := stateFixture(t, intent)
	s.exitCode = 3
	run := approveAndExecute(t, h, intent)
	if s.calls != 1 || !slices.Equal(s.args, intent.Args) || !s.installed {
		t.Fatalf("calls %d args %q installed %v", s.calls, s.args, s.installed)
	}
	status, err := h.Status(context.Background(), run)
	if err != nil || status["state"] != "completed" {
		t.Fatalf("status %v: %v", status, err)
	}
	data, _ := json.Marshal(status["steps"].(map[string]any)["execute"])
	var execute struct {
		Output struct {
			Verification string             `json:"verification"`
			Execution    contract.Execution `json:"execution"`
		} `json:"output"`
	}
	if err = json.Unmarshal(data, &execute); err != nil {
		t.Fatal(err)
	}
	if execute.Output.Verification != "satisfied" || execute.Output.Execution.Data == nil || execute.Output.Execution.Data.ExitCode == nil || *execute.Output.Execution.Data.ExitCode != 3 {
		t.Fatalf("execute step %s", data)
	}
	if installations(t, h) != 1 {
		t.Fatal("run changed the inventory")
	}
}

func TestPlanRefusesInputsTheActionDoesNotTake(t *testing.T) {
	h, _ := stateFixture(t, contract.Intent{Action: contract.Remove, Scope: "test", Package: "demo", Version: "1"})
	for _, intent := range []contract.Intent{
		{Action: contract.Remove, Scope: "test", Package: "demo", Version: "1", Source: &contract.Source{Path: "/tmp/x", SHA256: strings.Repeat("a", 64)}},
		{Action: contract.Remove, Scope: "test", Package: "demo", Version: "1", Args: []string{"--force"}},
		{Action: contract.Update, Scope: "test", Package: "demo", Version: "2"},
	} {
		if _, err := h.Plan(context.Background(), "test", contract.PrepareRequest(intent)); !errors.Is(err, contract.ErrInvalid) {
			t.Fatalf("%+v: %v", intent, err)
		}
	}
}

func TestPlanReportsAnUnsupportedAction(t *testing.T) {
	intent := contract.Intent{Action: contract.Run, Scope: "test", Package: "demo", Version: "1"}
	h, s := stateFixture(t, intent)
	s.reply = []byte(`{"apiVersion":"ext.io/v1","kind":"response","verb":"prepare","outcome":"unsupported"}`)
	if _, err := h.Plan(context.Background(), "test", contract.PrepareRequest(intent)); !errors.Is(err, contract.ErrUnsupported) {
		t.Fatalf("want unsupported: %v", err)
	}
}

func TestPlanRefusesTheFormerActionWire(t *testing.T) {
	intent := contract.Intent{Action: contract.Remove, Scope: "test", Package: "demo", Version: "1"}
	h, s := stateFixture(t, intent)
	former, err := json.Marshal(s.plan) // an ext.action/v1 plan, as adapters returned before ext.io/v1
	if err != nil {
		t.Fatal(err)
	}
	s.reply = former
	if _, err = h.Plan(context.Background(), "test", contract.PrepareRequest(intent)); !errors.Is(err, contract.ErrInvalid) {
		t.Fatalf("want invalid: %v", err)
	}
	if s.calls != 0 {
		t.Fatal("executed")
	}
}

func TestPlanRefusesARetargetedExpectation(t *testing.T) {
	intent := contract.Intent{Action: contract.Remove, Scope: "test", Package: "demo", Version: "1"}
	h, s := stateFixture(t, intent)
	s.plan.Expected.Version = "2"
	if _, err := h.Plan(context.Background(), "test", contract.PrepareRequest(intent)); !errors.Is(err, contract.ErrInvalid) {
		t.Fatalf("want invalid: %v", err)
	}
}
