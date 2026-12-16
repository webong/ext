// approved-action is a single-writer application example, not an Ext command.
// Policy belongs here: Agenda proposes transitions, Ledger persists them, and
// Plugin supplies reviewed execution snapshots. No manager is selected by name.
package main

import (
	"context"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/agenda"
	native "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/host/store"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/storelayout"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

const namespace = "ext.workflow"
const runID = "action"

type call struct {
	Operation   string          `json:"operation"`
	Payload     json.RawMessage `json:"payload,omitempty"`
	Arguments   []string        `json:"arguments,omitempty"`
	RealCommand string          `json:"real_command,omitempty"`
}
type pin struct {
	Path   string `json:"path"`
	SHA256 string `json:"sha256"`
}
type request struct {
	Package       string             `json:"package"`
	Manifest      string             `json:"manifest"`
	PackageDigest string             `json:"package_digest"`
	Transport     string             `json:"transport"`
	Contract      pledge.ContractRef `json:"contract"`
	Inspect       call               `json:"inspect"`
	Execute       call               `json:"execute"`
	Verify        call               `json:"verify"`
	Before        string             `json:"before"`
	After         string             `json:"after"`
	Inputs        []pin              `json:"inputs"`
}
type proposal struct {
	Request  request `json:"request"`
	Observed string  `json:"observed"`
}
type host struct {
	engine  *agenda.Library
	db      *native.NativeStore
	plugins *library.Described
	root    string
}

func main() {
	state := flag.String("state", "", "private persistent workflow directory")
	source := flag.String("request", "", "reviewed request JSON (plan only)")
	approval := flag.String("approve", "", "exact proposal SHA-256 (approve only)")
	interrupt := flag.String("interrupt", "", "acceptance only: before-effect or after-effect")
	flag.Parse()
	if *state == "" || flag.NArg() != 1 {
		fmt.Fprintln(os.Stderr, "usage: approved-action -state DIR [-request FILE|-approve DIGEST] plan|approve|execute|resume|status")
		os.Exit(2)
	}
	if err := run(*state, *source, *approval, *interrupt, flag.Arg(0)); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
func run(root, source, approval, interrupt, command string) error {
	if !filepath.IsAbs(root) {
		return errors.New("state must be absolute")
	}
	if interrupt != "" && (command != "execute" || interrupt != "before-effect" && interrupt != "after-effect") {
		return errors.New("invalid interruption point")
	}
	if command == "plan" {
		if err := os.Mkdir(root, 0700); err != nil {
			return err
		}
	} else if _, err := os.Stat(root); err != nil {
		return err
	}
	a, err := agenda.Open(os.Getenv("EXT_AGENDA_LIBRARY"))
	if err != nil {
		return err
	}
	l, err := library.Open(os.Getenv("EXT_LEDGER_LIBRARY"))
	if err != nil {
		return err
	}
	bound, err := native.Bind(l)
	if err != nil {
		return err
	}
	db, err := bound.OpenStore(context.Background(), "file", filepath.Join(root, "graph"), native.Options{})
	if err != nil {
		return err
	}
	defer db.Close()
	p, err := library.Open(os.Getenv("EXT_PLEDGE_LIBRARY"))
	if err != nil {
		return err
	}
	api, err := library.BindInterface(p, "ext_pledge", 1)
	if err != nil {
		return err
	}
	plugins, err := library.Describe(api)
	if err != nil {
		return err
	}
	h := host{a, db, plugins, root}
	switch command {
	case "plan":
		return h.plan(source)
	case "approve":
		return h.approve(approval)
	case "execute", "resume":
		return h.execute(command == "resume", interrupt)
	case "status":
		snapshot, err := db.Snapshot(context.Background(), namespace)
		if err != nil {
			return err
		}
		return json.NewEncoder(os.Stdout).Encode(snapshot)
	default:
		return errors.New("unknown command")
	}
}
func (h host) apply(kind, id string, fields map[string]any) (agenda.TransitionResult, error) {
	snapshot, err := h.db.Snapshot(context.Background(), namespace)
	if err != nil {
		return agenda.TransitionResult{}, err
	}
	data, err := json.Marshal(snapshot)
	if err != nil {
		return agenda.TransitionResult{}, err
	}
	fields["kind"], fields["id"], fields["run_id"] = kind, id, runID
	p, err := h.engine.Transition(data, fields)
	if err != nil {
		return p, fmt.Errorf("%s %s: %w", kind, id, err)
	}
	if string(p.Transaction) == "null" {
		return p, nil
	}
	var tx native.Transaction
	if err = json.Unmarshal(p.Transaction, &tx); err != nil {
		return p, err
	}
	commit, err := h.db.Apply(context.Background(), tx)
	if err != nil {
		return p, err
	}
	if commit.Replayed {
		return p, errors.New("replayed commit is not fresh dispatch authority")
	}
	return p, nil
}
func (h host) claim(step string) error {
	p, err := h.apply("claim", "claim-"+step, map[string]any{"work_id": "work/action/" + step, "claim_id": step + "-1", "attempt": 1})
	if err == nil && string(p.Transaction) == "null" {
		return errors.New("claim already committed; use resume instead of redispatch")
	}
	return err
}
func (h host) complete(step, outcome string, output any) error {
	event := map[string]any{"work_id": "work/action/" + step, "claim_id": step + "-1", "attempt": 1, "outcome": outcome}
	if output != nil {
		event["output"] = output
	}
	_, err := h.apply("complete", step+"-"+outcome, event)
	return err
}
func (h host) work(step string) (native.Vertex, error) {
	return h.db.GetVertex(context.Background(), namespace, "work/action/"+step)
}
func (h host) plan(path string) error {
	var r request
	data, err := readBounded(path)
	if err != nil {
		return err
	}
	decoder := json.NewDecoder(strings.NewReader(string(data)))
	decoder.DisallowUnknownFields()
	if err = decoder.Decode(&r); err != nil {
		return err
	}
	if !filepath.IsAbs(r.Package) || len(r.PackageDigest) != 64 || r.Before == r.After || r.Inspect.Operation == "" || r.Execute.Operation == "" || r.Verify.Operation == "" {
		return errors.New("request requires absolute package, reviewed package digest, operations and distinct before/after observations")
	}
	if err := checkPins(r.Inputs); err != nil {
		return err
	}
	schemaJSON, err := h.engine.Schema()
	if err != nil {
		return err
	}
	var schema native.Schema
	if err = json.Unmarshal(schemaJSON, &schema); err != nil {
		return err
	}
	if err = h.db.Register(context.Background(), schema); err != nil {
		return err
	}
	definition := json.RawMessage(`{"id":"approved-action","version":"1","steps":[
 {"id":"inspect","kind":"invoke","contract":"example.action/v1","operation":"inspect"},
 {"id":"propose","kind":"invoke","contract":"example.action/v1","operation":"propose","requires":["inspect"]},
 {"id":"approve","kind":"wait","signal":"approval","requires":["propose"]},
 {"id":"execute","kind":"invoke","contract":"example.action/v1","operation":"execute","requires":["approve"]},
 {"id":"verify","kind":"invoke","contract":"example.action/v1","operation":"verify","requires":["execute"]}]}`)
	if _, err = h.apply("start", "start", map[string]any{"definition": definition}); err != nil {
		return err
	}
	if err = h.claim("inspect"); err != nil {
		return err
	}
	observed, err := h.invoke(r, r.Inspect, false)
	if err != nil {
		return err
	}
	if observed != r.Before {
		return fmt.Errorf("precondition mismatch: expected %q, observed %q", r.Before, observed)
	}
	if err = h.complete("inspect", "succeeded", observed); err != nil {
		return err
	}
	if err = h.claim("propose"); err != nil {
		return err
	}
	p := proposal{r, observed}
	if err = h.complete("propose", "succeeded", p); err != nil {
		return err
	}
	return json.NewEncoder(os.Stdout).Encode(map[string]any{"proposal": p, "approval_digest": digest(p), "state": "awaiting approval"})
}
func (h host) proposal() (proposal, error) {
	v, err := h.work("propose")
	if err != nil {
		return proposal{}, err
	}
	if v.Attributes["state"] != "succeeded" {
		return proposal{}, errors.New("proposal is not complete")
	}
	data, err := json.Marshal(v.Attributes["output"])
	if err != nil {
		return proposal{}, err
	}
	var p proposal
	err = json.Unmarshal(data, &p)
	return p, err
}
func (h host) approve(value string) error {
	p, err := h.proposal()
	if err != nil {
		return err
	}
	if value == "" || value != digest(p) {
		return errors.New("approval does not match this exact proposal")
	}
	_, err = h.apply("signal", "approved", map[string]any{"work_id": "work/action/approve", "signal": "approval", "outcome": "succeeded", "output": value})
	if err == nil {
		fmt.Println("Approved", value)
	}
	return err
}
func (h host) execute(resume bool, interrupt string) error {
	p, err := h.proposal()
	if err != nil {
		return err
	}
	approval, err := h.work("approve")
	if err != nil {
		return err
	}
	if approval.Attributes["state"] != "succeeded" || approval.Attributes["output"] != digest(p) {
		return errors.New("matching approval is required")
	}
	work, err := h.work("execute")
	if err != nil {
		return err
	}
	state, _ := work.Attributes["state"].(string)
	switch state {
	case "pending":
		if resume {
			return errors.New("no dispatched action to recover; use execute")
		}
		if err = checkPins(p.Request.Inputs); err != nil {
			return err
		}
		before, err := h.invoke(p.Request, p.Request.Inspect, false)
		if err != nil {
			return err
		}
		if before != p.Observed {
			return errors.New("state changed since inspection; create a new proposal")
		}
		if err = h.claim("execute"); err != nil {
			return err
		}
		if interrupt == "before-effect" {
			os.Exit(77)
		}
		if _, err = h.invoke(p.Request, p.Request.Execute, true); err != nil {
			_ = h.complete("execute", "unknown", nil)
			return fmt.Errorf("execution outcome uncertain; resume to inspect: %w", err)
		}
		if interrupt == "after-effect" {
			os.Exit(77)
		}
		// A successful exit is not proof of the intended effect. Reconcile it first.
		if err = h.complete("execute", "unknown", nil); err != nil {
			return err
		}
	case "claimed", "unknown":
		if !resume {
			return errors.New("action may have run; use resume, never redispatch")
		}
		if state == "claimed" {
			if err = h.complete("execute", "unknown", nil); err != nil {
				return err
			}
		}
	case "succeeded":
	default:
		return fmt.Errorf("cannot execute in state %q", state)
	}
	if state != "succeeded" {
		observed, err := h.invoke(p.Request, p.Request.Verify, false)
		if err != nil {
			return err
		}
		if observed != p.Request.After {
			return fmt.Errorf("outcome remains unknown: verification returned %q; no action was repeated", observed)
		}
		if err = h.complete("execute", "succeeded", observed); err != nil {
			return err
		}
	}
	verify, err := h.work("verify")
	if err != nil {
		return err
	}
	if verify.Attributes["state"] == "pending" {
		if err = h.claim("verify"); err != nil {
			return err
		}
	}
	observed, err := h.invoke(p.Request, p.Request.Verify, false)
	if err != nil {
		return err
	}
	if observed != p.Request.After {
		return errors.New("verification mismatch")
	}
	if verify.Attributes["state"] != "succeeded" {
		if err = h.complete("verify", "succeeded", observed); err != nil {
			return err
		}
	}
	run, err := h.db.GetVertex(context.Background(), namespace, "run/action")
	if err != nil {
		return err
	}
	if run.Attributes["state"] != "completed" {
		return errors.New("workflow did not complete")
	}
	fmt.Println("Verified completed workflow; no uncertain action was repeated")
	return nil
}
func digest(v any) string { data, _ := json.Marshal(v); return fmt.Sprintf("%x", sha256.Sum256(data)) }
func readBounded(path string) ([]byte, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	data, err := io.ReadAll(io.LimitReader(f, 1<<20+1))
	if err == nil && len(data) > 1<<20 {
		return nil, errors.New("input exceeds 1 MiB")
	}
	return data, err
}
func checkPins(pins []pin) error {
	for _, p := range pins {
		if !filepath.IsAbs(p.Path) {
			return errors.New("input paths must be absolute")
		}
		data, err := readBounded(p.Path)
		if err != nil {
			return err
		}
		if fmt.Sprintf("%x", sha256.Sum256(data)) != p.SHA256 {
			return fmt.Errorf("input changed: %s", p.Path)
		}
	}
	return nil
}

func (h host) invoke(r request, c call, mutating bool) (string, error) {
	if mutating {
		copied, cleanup, err := snapshotInputs(h.root, c, r.Inputs)
		if err != nil {
			return "", err
		}
		defer cleanup()
		c = copied
	}

	data, err := readBounded(filepath.Join(r.Package, r.Manifest))
	if err != nil {
		return "", err
	}
	var m packagekit.Manifest
	if err = json.Unmarshal(data, &m); err != nil {
		return "", err
	}
	layout := storelayout.Layout{ManifestPath: r.Manifest}
	if _, err = layout.Normalize(); err != nil {
		return "", err
	}
	row := map[string]any{"manifest": m, "directory": r.Package, "digest": r.PackageDigest}
	switch r.Transport {
	case "process":
		delete(row, "digest")
		graph, err := h.plugins.Open("execution_graph", map[string]any{"packages": []any{row}, "root": map[string]any{"identity": m.Descriptor.Identity, "contract": r.Contract}, "os": runtime.GOOS, "arch": runtime.GOARCH, "temp_root": h.root, "layout": layout}, nil)
		if err != nil {
			return "", err
		}
		defer graph.Close()
		if err = graph.Call("start", map[string]any{"reviews": []any{map[string]any{"identity": m.Descriptor.Identity, "digest": r.PackageDigest}}, "timeout_ms": 5000}, nil); err != nil {
			return "", err
		}
		var response pledge.Response
		err = graph.Call("call", map[string]any{"call": map[string]any{"contract": r.Contract, "operation": c.Operation, "payload": c.Payload}, "timeout_ms": 30000}, &response)
		if err != nil {
			return "", err
		}
		if response.Error != nil {
			return "", response.Error
		}
		var output string
		err = json.Unmarshal(response.Payload, &output)
		return output, err
	case "adapter":
		scope, err := h.plugins.Open("command_scope", map[string]any{"packages": []any{row}, "root": m.Descriptor.Identity, "os": runtime.GOOS, "arch": runtime.GOARCH, "temp_root": h.root, "layout": layout}, nil)
		if err != nil {
			return "", err
		}
		defer scope.Close()
		var view struct{ Directory string }
		if err = scope.Call("view", nil, &view); err != nil {
			return "", err
		}
		packages, err := store.NewWithLayout(view.Directory, store.Limits{}, layout)
		if err != nil {
			return "", err
		}
		installed, err := packages.Load(m.Name())
		if err != nil {
			return "", err
		}
		digest, err := pledge.DirectoryDigest(installed.Directory)
		if err != nil {
			return "", err
		}
		entry, err := packages.ResolveEntrypoint(m.Name(), "ext.adapter", "2.0", "ext.adapter/2.0", digest)
		if err != nil {
			return "", err
		}
		// Do not inherit another host's broker or adapter selection. The reviewed
		// invocation supplies its own real command; ordinary OS environment remains.
		var env []string
		for _, entry := range os.Environ() {
			key, _, _ := strings.Cut(entry, "=")
			if key != "" && !strings.HasPrefix(key, "EXT_") {
				env = append(env, entry)
			}
		}
		// The adapter contract's arguments and environment are the engine's.
		prepared, err := pledge.PrepareAdapter(pledge.AdapterCall{Executable: entry.Path, ID: m.Name(), Version: "2.0",
			Operation: c.Operation, Environment: env,
			Adapter: pledge.AdapterRequest{Selection: new(string), Arguments: c.Arguments, RealCommand: c.RealCommand, Project: h.root}})
		if err != nil {
			return "", err
		}
		ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
		defer cancel()
		cmd := exec.CommandContext(ctx, prepared.Program)
		cmd.Args, cmd.Env = prepared.Arguments, prepared.Environment
		cmd.WaitDelay = 2 * time.Second
		out := &boundedOutput{}
		failure := &boundedOutput{}
		cmd.Stdout, cmd.Stderr = out, failure
		if err = cmd.Run(); err != nil {
			return "", fmt.Errorf("adapter: %w: %s", err, failure.data)
		}
		if out.overflow || failure.overflow {
			return "", errors.New("adapter output exceeds bound")
		}
		return strings.TrimSpace(string(out.data)), nil
	default:
		return "", errors.New("transport must be process or adapter")
	}
}

type boundedOutput struct {
	data     []byte
	overflow bool
}

func (b *boundedOutput) Write(p []byte) (int, error) {
	if len(b.data)+len(p) > 1<<20 {
		b.overflow = true
	} else {
		b.data = append(b.data, p...)
	}
	return len(p), nil
}

// Execute reads pinned inputs from private copies, not from mutable source paths.
// Recipes reference them as exact argument or JSON string values.
func snapshotInputs(root string, c call, pins []pin) (call, func(), error) {
	dir, err := os.MkdirTemp(root, "inputs-")
	if err != nil {
		return c, nil, err
	}
	cleanup := func() { _ = os.RemoveAll(dir) }
	fail := func(err error) (call, func(), error) { cleanup(); return c, nil, err }
	c.Arguments = append([]string(nil), c.Arguments...)
	for i, p := range pins {
		data, err := readBounded(p.Path)
		if err != nil {
			return fail(err)
		}
		if fmt.Sprintf("%x", sha256.Sum256(data)) != p.SHA256 {
			return fail(errors.New("input changed before dispatch"))
		}
		folder := filepath.Join(dir, fmt.Sprint(i))
		if err = os.Mkdir(folder, 0700); err != nil {
			return fail(err)
		}
		path := filepath.Join(folder, filepath.Base(p.Path))
		if err = os.WriteFile(path, data, 0600); err != nil {
			return fail(err)
		}
		found := false
		replace := func(value string) (string, error) {
			if value == p.Path {
				found = true
				return path, nil
			}
			if strings.Contains(value, p.Path) {
				return "", errors.New("input references must be exact argument or JSON string values")
			}
			return value, nil
		}
		for i, arg := range c.Arguments {
			c.Arguments[i], err = replace(arg)
			if err != nil {
				return fail(err)
			}
		}
		if len(c.Payload) > 0 {
			var value any
			if err = json.Unmarshal(c.Payload, &value); err != nil {
				return fail(err)
			}
			var walk func(any) (any, error)
			walk = func(v any) (any, error) {
				switch x := v.(type) {
				case string:
					return replace(x)
				case []any:
					for i, item := range x {
						x[i], err = walk(item)
						if err != nil {
							return nil, err
						}
					}
				case map[string]any:
					for key, item := range x {
						x[key], err = walk(item)
						if err != nil {
							return nil, err
						}
					}
				}
				return v, nil
			}
			value, err = walk(value)
			if err != nil {
				return fail(err)
			}
			c.Payload, err = json.Marshal(value)
			if err != nil {
				return fail(err)
			}
		}
		if !found {
			return fail(fmt.Errorf("pinned input is not an exact execute argument: %s", p.Path))
		}
	}
	return c, cleanup, nil
}
