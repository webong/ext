package action

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"io"
	"strings"
	"testing"

	contract "github.com/webong/ext/src/ctx/system/service/action"
)

func TestElevatedActionRequiresGrantAndRunsThroughElevator(t *testing.T) {
	ctx := context.Background()

	// 1. Without CheckGrant/Elevate hooks, elevated plans are refused.
	h, s, req := fixture(t)
	s.plan.Privilege = "elevated"
	if _, err := h.Plan(ctx, "test", req); err == nil || !strings.Contains(err.Error(), "separate grant") {
		t.Fatalf("expected denial without grant/elevator hooks, got %v", err)
	}

	// 2. When CheckGrant denies, planning is refused.
	h.CheckGrant = func(context.Context, Selection, string) error { return errors.New("grant absent") }
	h.Elevate = func(context.Context, Session, contract.Invocation) (contract.Execution, error) {
		t.Fatal("elevator must not be called when grant is absent")
		return contract.Execution{}, nil
	}
	if _, err := h.Plan(ctx, "test", req); err == nil || !strings.Contains(err.Error(), "grant absent") {
		t.Fatalf("expected grant denial, got %v", err)
	}

	// 3. With active grant + elevator, full Plan -> Approve -> Execute -> Verify succeeds.
	elevatedCalls := 0
	h.CheckGrant = func(context.Context, Selection, string) error { return nil }
	h.Elevate = func(ctx context.Context, sess Session, inv contract.Invocation) (contract.Execution, error) {
		elevatedCalls++
		s.installed = true
		return contract.Execution{APIVersion: contract.APIVersion, Outcome: "applied"}, nil
	}
	planned, err := h.Plan(ctx, "test", req)
	if err != nil {
		t.Fatalf("Plan failed: %v", err)
	}
	if err := h.Approve(ctx, planned.Proposal.Run, planned.Digest); err != nil {
		t.Fatalf("Approve failed: %v", err)
	}
	if err := h.Execute(ctx, planned.Proposal.Run, false); err != nil {
		t.Fatalf("Execute failed: %v", err)
	}
	if elevatedCalls != 1 {
		t.Fatalf("expected 1 elevated call, got %d", elevatedCalls)
	}
	if s.calls != 0 {
		t.Fatalf("unprivileged execute must not be called for elevated plan (got %d)", s.calls)
	}
}

func TestPinnedHTTPSNetworkSourceWorkflow(t *testing.T) {
	ctx := context.Background()
	h, s, _ := fixture(t)
	body := []byte("verified remote archive bytes")
	sum := sha256.Sum256(body)
	hexSum := hex.EncodeToString(sum[:])

	intent := contract.Intent{
		Action:  "install",
		Scope:   "test",
		Package: "demo",
		Version: "1",
		Source:  &contract.Source{URL: "https://releases.example.com/demo-1.tar.gz", SHA256: hexSum},
	}
	s.plan.Intent = intent
	req := contract.Prepare{APIVersion: contract.APIVersion, Intent: intent}

	// Mismatched bytes from Fetch are rejected before execute runs.
	h.Fetch = func(ctx context.Context, url, want string, dest io.Writer) error {
		_, err := dest.Write([]byte("tampered bytes"))
		return err
	}
	planned, err := h.Plan(ctx, "test", req)
	if err != nil {
		t.Fatalf("Plan failed: %v", err)
	}
	if err := h.Approve(ctx, planned.Proposal.Run, planned.Digest); err != nil {
		t.Fatalf("Approve failed: %v", err)
	}
	if err := h.Execute(ctx, planned.Proposal.Run, false); err == nil || !strings.Contains(err.Error(), "differs from pinned sha256") {
		t.Fatalf("expected sha256 mismatch error, got %v", err)
	}
	if s.calls != 0 {
		t.Fatalf("execute must not run on tampered download")
	}

	// Matching bytes from Fetch pass verification and complete the workflow.
	h.Fetch = func(ctx context.Context, url, want string, dest io.Writer) error {
		_, err := dest.Write(body)
		return err
	}
	if err := h.Execute(ctx, planned.Proposal.Run, false); err != nil {
		t.Fatalf("Execute with valid download failed: %v", err)
	}
	if s.calls != 1 {
		t.Fatalf("expected 1 execute call, got %d", s.calls)
	}
}
