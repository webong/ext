// Package action is CTX's approval policy over Agenda, Plugin-backed sessions,
// and the C ledger. Installer mechanics are supplied by adapters.
package action

import (
	"context"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/agenda"
	ledger "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/src/ctx/inventory"
	contract "github.com/webong/ext/src/ctx/system/service/action"
)

const Namespace = "ext.workflow"

var runPattern = regexp.MustCompile(`^[a-f0-9]{32}$`)
var ErrBlocked = errors.New("action outcome is uncertain; no execution was repeated")

type Selection struct {
	Installer string            `json:"installer"`
	Identity  pledge.Identity   `json:"identity"`
	Digests   map[string]string `json:"digests"`
}

// Session is a reviewed, immutable dependency snapshot. Call must honor ctx,
// bound output and refuse any operation other than the three action phases.
type Session interface {
	Selection() Selection
	Call(context.Context, string, []byte) ([]byte, error)
	Close() error
}
type Host struct {
	Agenda  *agenda.Library
	Store   *ledger.NativeStore
	Open    func(context.Context, string) (Session, error)
	Scratch string
	// CheckGrant verifies a separate per-digest elevation grant before planning
	// or dispatching an operation whose plan declares privilege "elevated".
	// Both CheckGrant and Elevate must be set for elevated plans to be admitted.
	CheckGrant func(context.Context, Selection, string) error
	// Elevate dispatches an approved elevated execution phase through the host's
	// OS elevator (after recording ext.privilege intent and before recording outcome).
	Elevate func(context.Context, Session, contract.Request) (contract.Execution, error)
	// Fetch downloads a pinned HTTPS network source into dest; the host verifies
	// the exact SHA-256 and MaxSourceBytes bound before handing a private local
	// snapshot to execute.
	Fetch func(ctx context.Context, url, expectedSHA256 string, dest io.Writer) error
}
type Proposal struct {
	Run               string        `json:"run"`
	Adapter           Selection     `json:"adapter"`
	InventoryRevision uint64        `json:"inventory_revision"`
	Plan              contract.Plan `json:"plan"`
}
type Planned struct {
	Proposal Proposal `json:"proposal"`
	Digest   string   `json:"approval_digest"`
}

// Digest preserves the proposal wire digest for callers. Runtime decisions use
// Agenda; TestNativeProposalDigestCompatibility pins this helper to its C profile.
func Digest(p Proposal) string {
	data, _ := json.Marshal(p)
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}
func (h Host) init(ctx context.Context) error {
	if h.Agenda == nil || h.Store == nil || h.Open == nil {
		return errors.New("action host requires Agenda, ledger and an adapter opener")
	}
	data, err := h.Agenda.Schema()
	if err != nil {
		return err
	}
	var schema ledger.Schema
	if err = json.Unmarshal(data, &schema); err != nil {
		return err
	}
	return h.Store.Register(ctx, schema)
}

// prepare asks the adapter to plan intent and builds the approved record.
func (h Host) prepare(ctx context.Context, s Session, intent contract.Intent) (contract.Plan, error) {
	var prepared contract.Prepared
	if err := h.call(ctx, s, contract.VerbPrepare, contract.PrepareRequest(intent), &prepared); err != nil {
		return contract.Plan{}, err
	}
	return prepared.Plan(intent)
}

// Plan takes an ext.io/v1 prepare request for the ext.action/v1 capability.
func (h Host) Plan(ctx context.Context, installer string, request contract.Request) (Planned, error) {
	fail := func(e error) (Planned, error) { return Planned{}, e }
	if err := request.Validate(); err != nil {
		return fail(err)
	}
	if request.Verb != contract.VerbPrepare {
		return fail(fmt.Errorf("%w: planning takes a prepare request", contract.ErrInvalid))
	}
	intent := request.Data.Intent()
	if err := h.init(ctx); err != nil {
		return fail(err)
	}
	s, err := h.Open(ctx, installer)
	if err != nil {
		return fail(err)
	}
	defer s.Close()
	plan, err := h.prepare(ctx, s, intent)
	if err != nil {
		return fail(err)
	}
	if plan.Privilege != "none" {
		if h.CheckGrant == nil || h.Elevate == nil {
			return fail(errors.New("denied: elevated actions require a separate grant; this host supports none"))
		}
		if err = h.CheckGrant(ctx, s.Selection(), "execute"); err != nil {
			return fail(fmt.Errorf("denied: %w", err))
		}
	}
	namespace, schema, err := h.Store.InventoryNamespace(ctx, installer)
	if err != nil {
		return fail(err)
	}
	if err = h.Store.Register(ctx, schema); err != nil {
		return fail(err)
	}
	prior, err := h.Store.Snapshot(ctx, namespace)
	if err != nil {
		return fail(err)
	}
	random := make([]byte, 16)
	if _, err = rand.Read(random); err != nil {
		return fail(err)
	}
	p := Proposal{hex.EncodeToString(random), s.Selection(), prior.Revision, plan}
	if p.Adapter.Installer != installer || p.Adapter.Identity.ID == "" || len(p.Adapter.Digests) == 0 {
		return fail(errors.New("invalid adapter selection"))
	}
	decision, err := h.Agenda.Action("action_proposal", map[string]any{"proposal": p, "intent": intent})
	if err != nil {
		return fail(err)
	}
	definition := json.RawMessage(`{"id":"ctx-action","version":"1","steps":[
 {"id":"prepare","kind":"invoke","contract":"ext.action/v1","operation":"prepare"},
 {"id":"approve","kind":"wait","signal":"approval","requires":["prepare"]},
 {"id":"execute","kind":"invoke","contract":"ext.action/v1","operation":"execute","requires":["approve"]},
 {"id":"verify","kind":"invoke","contract":"ext.action/v1","operation":"verify","requires":["execute"]},
 {"id":"inventory","kind":"invoke","contract":"ctx.inventory/v1","operation":"publish","requires":["verify"]}]}`)
	if _, err = h.apply(ctx, p.Run, "start", "start", map[string]any{"definition": definition}); err != nil {
		return fail(err)
	}
	if err = h.claim(ctx, p.Run, "prepare"); err != nil {
		return fail(err)
	}
	if err = h.complete(ctx, p.Run, "prepare", "succeeded", p); err != nil {
		return fail(err)
	}
	return Planned{p, decision.Digest}, nil
}
func (h Host) Proposal(ctx context.Context, run string) (Proposal, error) {
	if !runPattern.MatchString(run) {
		return Proposal{}, contract.ErrInvalid
	}
	v, err := h.work(ctx, run, "prepare")
	if err != nil {
		return Proposal{}, err
	}
	if v.Attributes["state"] != "succeeded" {
		return Proposal{}, errors.New("proposal is incomplete")
	}
	data, err := json.Marshal(v.Attributes["output"])
	if err != nil {
		return Proposal{}, err
	}
	var p Proposal
	if err = json.Unmarshal(data, &p); err != nil {
		return p, err
	}
	if p.Run != run {
		return p, contract.ErrInvalid
	}
	return p, p.Plan.Validate()
}
func (h Host) Approve(ctx context.Context, run, digest string) error {
	p, err := h.Proposal(ctx, run)
	if err != nil {
		return err
	}
	if _, err = h.Agenda.Action("action_approve", map[string]any{"proposal": p, "digest": digest}); err != nil {
		return err
	}
	_, err = h.apply(ctx, run, "signal", "approval", map[string]any{"work_id": workID(run, "approve"), "signal": "approval", "outcome": "succeeded", "output": digest})
	return err
}

// Execute dispatches only fresh claims. Resume verifies uncertain effects and
// retries only read-only verification/inventory publication, never execution.
func (h Host) Execute(ctx context.Context, run string, resume bool) error {
	p, err := h.Proposal(ctx, run)
	if err != nil {
		return err
	}
	approved, err := h.work(ctx, run, "approve")
	if err != nil {
		return err
	}
	s, err := h.Open(ctx, p.Adapter.Installer)
	if err != nil {
		return err
	}
	defer s.Close()
	work, err := h.work(ctx, run, "execute")
	if err != nil {
		return err
	}
	privGranted := false
	if p.Plan.Privilege == "elevated" && h.CheckGrant != nil && h.Elevate != nil {
		privGranted = h.CheckGrant(ctx, s.Selection(), "execute") == nil
	}
	decision, err := h.Agenda.Action("action_admit", map[string]any{"proposal": p, "approval": approved.Attributes, "selection": s.Selection(), "work": work.Attributes, "resume": resume, "privilege_granted": privGranted})
	if err != nil {
		return fmt.Errorf("%w: %w", ErrBlocked, err)
	}
	claim := run + "-execute-1"
	// reported is the adapter's execute response when this call received one.
	var reported *contract.Execution
	switch decision.Next {
	case "prepare":
		fresh, err := h.prepare(ctx, s, p.Plan.Intent)
		if err != nil {
			return err
		}
		if _, err = h.Agenda.Action("action_recheck", map[string]any{"proposal": p, "plan": fresh}); err != nil {
			return err
		}
		if p.Plan.Privilege == "elevated" {
			if h.CheckGrant == nil || h.Elevate == nil {
				return errors.New("denied: elevated actions require a separate grant; this host supports none")
			}
			if err = h.CheckGrant(ctx, s.Selection(), "execute"); err != nil {
				return fmt.Errorf("denied: %w", err)
			}
		}
		// Only install and update carry an artifact; remove and run act on the
		// exact installation the plan names.
		var snapshot *contract.Source
		if source := p.Plan.Intent.Source; source != nil {
			copied, cleanup, err := h.snapshotSource(ctx, *source)
			if err != nil {
				return err
			}
			defer cleanup()
			snapshot = &copied
		}
		invocation := p.Plan.Request(contract.VerbExecute, claim, snapshot)
		if err = h.claim(ctx, run, "execute"); err != nil {
			return err
		}
		var result contract.Execution
		var invokeErr error
		if p.Plan.Privilege == "elevated" {
			execCtx, cancel := context.WithTimeout(ctx, contract.ExecuteTimeout)
			result, invokeErr = h.Elevate(execCtx, s, invocation)
			cancel()
			if invokeErr == nil {
				invokeErr = result.Validate()
			}
		} else {
			invokeErr = h.call(ctx, s, contract.VerbExecute, invocation, &result)
		}
		// The effect stays unknown until verification resolves it; the adapter's
		// response (a run's exit code among it) is recorded with that resolution.
		if invokeErr == nil {
			reported = &result
		}
		if err = h.complete(ctx, run, "execute", "unknown", nil); err != nil {
			return err
		}
		if invokeErr != nil {
			return fmt.Errorf("%w: %v; use resume to verify", ErrBlocked, invokeErr)
		}
	case "recover":
		if err = h.complete(ctx, run, "execute", "unknown", nil); err != nil {
			return err
		}
	case "verify":
	default:
		return fmt.Errorf("unsupported action decision %q", decision.Next)
	}
	var evidence contract.Verification
	if err = h.call(ctx, s, contract.VerbVerify, p.Plan.Request(contract.VerbVerify, claim, nil), &evidence); err != nil {
		return fmt.Errorf("%w: %v", ErrBlocked, err)
	}
	if evidence.Evidence == nil {
		return fmt.Errorf("%w: verification %s without an inventory report", ErrBlocked, evidence.Outcome)
	}
	report, err := json.Marshal(evidence.Evidence.Inventory)
	if err != nil {
		return err
	}
	if err = h.Store.ValidateInventory(ctx, report); err != nil {
		return fmt.Errorf("%w: %w", ErrBlocked, err)
	}
	if _, err = h.Agenda.Action("action_verify", map[string]any{"proposal": p, "evidence": evidence}); err != nil {
		return fmt.Errorf("%w: %w", ErrBlocked, err)
	}
	if decision.ResolveExecution {
		resolved := map[string]any{"verification": evidence.Outcome}
		if reported != nil {
			resolved["execution"] = reported
		}
		if err = h.complete(ctx, run, "execute", "succeeded", resolved); err != nil {
			return err
		}
	}
	// These two steps have no external mutation and may recover their own claim.
	for _, step := range []string{"verify", "inventory"} {
		work, err = h.work(ctx, run, step)
		if err != nil {
			return err
		}
		if work.Attributes["state"] == "succeeded" {
			continue
		}
		if work.Attributes["state"] == "pending" {
			if err = h.claim(ctx, run, step); err != nil {
				return err
			}
		} else if work.Attributes["state"] != "claimed" {
			return fmt.Errorf("unexpected %s state", step)
		}
		if step == "inventory" {
			if err = inventory.Publish(ctx, h.Store, p.Adapter.Installer, evidence.Evidence.Inventory, time.Now().UTC()); err != nil {
				return err
			}
		}
		if err = h.complete(ctx, run, step, "succeeded", evidence); err != nil {
			return err
		}
	}
	runVertex, err := h.Store.GetVertex(ctx, Namespace, "run/"+run)
	if err != nil {
		return err
	}
	if runVertex.Attributes["state"] != "completed" {
		return errors.New("workflow did not complete")
	}
	return nil
}
func (h Host) Status(ctx context.Context, run string) (map[string]any, error) {
	p, err := h.Proposal(ctx, run)
	if err != nil {
		return nil, err
	}
	v, err := h.Store.GetVertex(ctx, Namespace, "run/"+run)
	if err != nil {
		return nil, err
	}
	steps := map[string]any{}
	for _, step := range []string{"prepare", "approve", "execute", "verify", "inventory"} {
		w, e := h.work(ctx, run, step)
		if e == nil {
			steps[step] = w.Attributes
		}
	}
	decision, err := h.Agenda.Action("action_proposal", map[string]any{"proposal": p})
	if err != nil {
		return nil, err
	}
	return map[string]any{"proposal": p, "approval_digest": decision.Digest, "state": v.Attributes["state"], "steps": steps}, nil
}
func workID(run, step string) string { return "work/" + run + "/" + step }
func (h Host) work(ctx context.Context, run, step string) (ledger.Vertex, error) {
	return h.Store.GetVertex(ctx, Namespace, workID(run, step))
}
func (h Host) claim(ctx context.Context, run, step string) error {
	_, err := h.apply(ctx, run, "claim", "claim-"+step, map[string]any{"work_id": workID(run, step), "claim_id": run + "-" + step + "-1", "attempt": 1})
	return err
}
func (h Host) complete(ctx context.Context, run, step, outcome string, output any) error {
	fields := map[string]any{"work_id": workID(run, step), "claim_id": run + "-" + step + "-1", "attempt": 1, "outcome": outcome}
	if output != nil {
		fields["output"] = output
	}
	_, err := h.apply(ctx, run, "complete", step+"-"+outcome, fields)
	return err
}
func (h Host) apply(ctx context.Context, run, kind, id string, fields map[string]any) (agenda.TransitionResult, error) {
	snapshot, err := h.Store.Snapshot(ctx, Namespace)
	if err != nil {
		return agenda.TransitionResult{}, err
	}
	data, err := json.Marshal(snapshot)
	if err != nil {
		return agenda.TransitionResult{}, err
	}
	fields["kind"], fields["id"], fields["run_id"] = kind, id, run
	result, err := h.Agenda.Transition(data, fields)
	if err != nil {
		return result, fmt.Errorf("%s %s: %w", kind, id, err)
	}
	if string(result.Transaction) == "null" {
		if kind == "claim" {
			_, err = h.Agenda.Action("claim_dispatch", map[string]any{"transaction": result.Transaction})
		}
		return result, err
	}
	var tx ledger.Transaction
	if err = json.Unmarshal(result.Transaction, &tx); err != nil {
		return result, err
	}
	commit, err := h.Store.Apply(ctx, tx)
	if err == nil && kind == "claim" {
		_, err = h.Agenda.Action("claim_dispatch", map[string]any{"transaction": result.Transaction, "commit": map[string]any{"namespace": commit.Namespace, "revision": commit.Revision, "replayed": commit.Replayed}, "work_id": fields["work_id"], "claim_id": fields["claim_id"], "attempt": fields["attempt"]})
	}
	return result, err
}
func (h Host) call(ctx context.Context, s Session, phase string, input any, output interface{ Validate() error }) error {
	limit := contract.ReadTimeout
	if phase == contract.VerbExecute {
		limit = contract.ExecuteTimeout
	}
	ctx, cancel := context.WithTimeout(ctx, limit)
	defer cancel()
	data, err := json.Marshal(input)
	if err != nil {
		return err
	}
	data, err = s.Call(ctx, phase, data)
	if err != nil {
		return err
	}
	return contract.Decode(data, output)
}
func (h Host) snapshotSource(ctx context.Context, source contract.Source) (contract.Source, func(), error) {
	if err := source.Validate(); err != nil {
		return contract.Source{}, nil, err
	}
	dir, err := os.MkdirTemp(h.Scratch, "ctx-action-input-")
	if err != nil {
		return contract.Source{}, nil, err
	}
	cleanup := func() { _ = os.RemoveAll(dir) }
	fail := func(e error) (contract.Source, func(), error) { cleanup(); return contract.Source{}, nil, e }
	if source.URL != "" {
		if h.Fetch == nil {
			return fail(errors.New("network source requires a host fetcher"))
		}
		dest := filepath.Join(dir, "source.bin")
		out, err := os.OpenFile(dest, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
		if err != nil {
			return fail(err)
		}
		hash := sha256.New()
		bw := &boundedWriter{w: io.MultiWriter(out, hash), limit: contract.MaxSourceBytes}
		fetchErr := h.Fetch(ctx, source.URL, source.SHA256, bw)
		err = errors.Join(fetchErr, out.Close())
		if err != nil {
			return fail(err)
		}
		if hex.EncodeToString(hash.Sum(nil)) != source.SHA256 {
			return fail(errors.New("changed: downloaded source content differs from pinned sha256"))
		}
		return contract.Source{Path: dest, SHA256: source.SHA256}, cleanup, nil
	}
	input, err := os.Open(source.Path)
	if err != nil {
		return fail(err)
	}
	defer input.Close()
	info, err := input.Stat()
	if err != nil {
		return fail(err)
	}
	if !info.Mode().IsRegular() || info.Size() > contract.MaxSourceBytes {
		return fail(contract.ErrTooLarge)
	}
	dest := filepath.Join(dir, filepath.Base(source.Path))
	out, err := os.OpenFile(dest, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
	if err != nil {
		return fail(err)
	}
	hash := sha256.New()
	count, copyErr := io.Copy(io.MultiWriter(out, hash), io.LimitReader(input, contract.MaxSourceBytes+1))
	err = errors.Join(copyErr, out.Close())
	if err != nil {
		return fail(err)
	}
	if count > contract.MaxSourceBytes {
		return fail(contract.ErrTooLarge)
	}
	if hex.EncodeToString(hash.Sum(nil)) != source.SHA256 {
		return fail(errors.New("changed: source content differs from approval"))
	}
	return contract.Source{Path: dest, SHA256: source.SHA256}, cleanup, nil
}

type boundedWriter struct {
	w     io.Writer
	n     int64
	limit int64
}

func (b *boundedWriter) Write(p []byte) (int, error) {
	if b.n+int64(len(p)) > b.limit {
		return 0, contract.ErrTooLarge
	}
	n, err := b.w.Write(p)
	b.n += int64(n)
	return n, err
}
