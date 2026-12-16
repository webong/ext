// This application owns the workflow loop and opens each C library directly.
package main

import (
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/packages"
	"io"
	"os"
	"path/filepath"
	"runtime"

	"github.com/webong/ext/pkg/ext-go/cengine/agenda"
	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/host/store"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

const (
	workflowNamespace = "ext.workflow"
	runID             = "demo"
	workID            = "work/demo/install"
	claimID           = "install-claim"
)

var contract = pledge.ContractRef{Name: "example.agenda", Version: "v1"}

func main() {
	guest := flag.String("guest", "", "path to the locally built example guest")
	backend := flag.String("backend", "file", "file or sqlite")
	flag.Parse()
	if err := run(*guest, *backend); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func run(guest, backend string) (err error) {
	if guest == "" || (backend != "file" && backend != "sqlite") {
		return errors.New("supply -guest and select file or sqlite with -backend")
	}
	engine, err := agenda.Open(os.Getenv("EXT_AGENDA_LIBRARY"))
	if err != nil {
		return fmt.Errorf("EXT_AGENDA_LIBRARY: %w", err)
	}
	graphStore, err := described("EXT_LEDGER_LIBRARY", "ext_ledger")
	if err != nil {
		return err
	}
	plugins, err := described("EXT_PLEDGE_LIBRARY", "ext_pledge")
	if err != nil {
		return err
	}
	root, err := os.MkdirTemp("", "ext-agenda-example-")
	if err != nil {
		return err
	}
	defer func() { err = errors.Join(err, os.RemoveAll(root)) }()
	directory := filepath.Join(root, "package")
	manifest, err := stageGuest(guest, directory)
	if err != nil {
		return err
	}
	// The demo reviews a guest it built and staged itself. Keep the same digest
	// for both sessions so reopening never authorizes a changed package.
	var digest string
	if err := plugins.Library().Call("directory_digest", map[string]any{"root": directory}, &digest); err != nil {
		return err
	}
	scratch := filepath.Join(root, "scratch")
	if err := os.Mkdir(scratch, 0700); err != nil {
		return err
	}
	phase := func(start bool) (err error) {
		db, err := graphStore.Open("store", map[string]any{
			"backend": backend, "path": filepath.Join(root, "graph"),
		}, nil)
		if err != nil {
			return err
		}
		defer func() { err = errors.Join(err, db.Close()) }()
		graph, err := plugins.Open("execution_graph", map[string]any{
			"packages": []any{map[string]any{"manifest": manifest, "directory": directory}},
			"root":     map[string]any{"identity": manifest.Descriptor.Identity, "contract": contract},
			"os":       runtime.GOOS, "arch": runtime.GOARCH, "temp_root": scratch,
		}, nil)
		if err != nil {
			return err
		}
		defer func() { err = errors.Join(err, graph.Close()) }()
		if err := graph.Call("start", map[string]any{
			"reviews":    []any{map[string]any{"identity": manifest.Descriptor.Identity, "digest": digest}},
			"timeout_ms": 5000,
		}, nil); err != nil {
			return err
		}
		host := workflow{engine: engine, db: db, graph: graph, marker: filepath.Join(root, "installed")}
		if start {
			return host.install(plugins.Library(), manifest)
		}
		return host.recover()
	}
	if err := phase(true); err != nil {
		return fmt.Errorf("install phase: %w", err)
	}
	// Simulate losing the outcome after dispatch by closing and reopening the
	// store without writing a completion. The cross-language fixture kills its
	// host process at this same point.
	if err := phase(false); err != nil {
		return fmt.Errorf("recovery phase: %w", err)
	}
	fmt.Printf("Agenda recovered a completed run through the %s store (install ran once)\n", backend)
	return nil
}

func described(variable, prefix string) (*library.Described, error) {
	native, err := library.Open(os.Getenv(variable))
	if err != nil {
		return nil, fmt.Errorf("%s: %w", variable, err)
	}
	api, err := library.BindInterface(native, prefix, 1)
	if err != nil {
		return nil, err
	}
	return library.Describe(api)
}

func stageGuest(guest, directory string) (packagekit.Manifest, error) {
	if err := os.Mkdir(directory, 0700); err != nil {
		return packagekit.Manifest{}, err
	}
	name := "guest"
	if runtime.GOOS == "windows" {
		name += ".exe"
	}
	source, err := os.Open(guest)
	if err != nil {
		return packagekit.Manifest{}, err
	}
	defer source.Close()
	path := filepath.Join(directory, name)
	destination, err := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0700)
	if err != nil {
		return packagekit.Manifest{}, err
	}
	_, err = io.Copy(destination, source)
	if err := errors.Join(err, destination.Close()); err != nil {
		return packagekit.Manifest{}, err
	}
	manifest, err := packages.ExecutableManifest("example/agenda", "", []pledge.Contract{{
		ContractRef: contract,
		Operations:  []pledge.Operation{{Name: "install"}, {Name: "verify"}},
	}}, path)
	if err != nil {
		return packagekit.Manifest{}, err
	}
	return manifest, store.WriteManifest(directory, manifest)
}

type workflow struct {
	engine    *agenda.Library
	db, graph *library.Object
	marker    string
}

func (h workflow) install(plugins *library.Object, manifest packagekit.Manifest) error {
	schema, err := h.engine.Schema()
	if err != nil {
		return err
	}
	if err := h.db.Call("register", map[string]any{"schema": schema}, nil); err != nil {
		return err
	}
	var projection struct{ Schema, Transaction json.RawMessage }
	if err := plugins.Call("package.graph", map[string]any{
		"packages": []packagekit.Manifest{manifest}, "os": runtime.GOOS, "arch": runtime.GOARCH,
	}, &projection); err != nil {
		return err
	}
	var facts ledger.Transaction
	if err := json.Unmarshal(projection.Transaction, &facts); err != nil {
		return err
	}
	if len(facts.Vertices) != 1 {
		return errors.New("expected one projected package vertex")
	}
	if err := h.db.Call("register", map[string]any{"schema": projection.Schema}, nil); err != nil {
		return err
	}
	if err := h.db.Call("apply", map[string]any{"transaction": projection.Transaction}, nil); err != nil {
		return err
	}
	definition := json.RawMessage(`{
		"id": "installer",
		"version": "1",
		"steps": [{
			"id": "install",
			"kind": "invoke",
			"contract": "example.agenda/v1",
			"operation": "install",
			"input": {"marker": {"source": "context", "pointer": "/marker"}}
		}]
	}`)
	if _, err := h.apply("start", "start", map[string]any{"definition": definition}); err != nil {
		return err
	}
	claim, err := h.apply("claim", "claim-install", map[string]any{
		"work_id": workID, "claim_id": claimID, "attempt": 1,
		"package": ledger.VertexRef{Namespace: facts.Namespace, ID: facts.Vertices[0].ID},
		"context": map[string]any{"marker": h.marker},
	})
	if err != nil {
		return err
	}
	var invocation struct{ Input json.RawMessage }
	if err := json.Unmarshal(claim.Invocation, &invocation); err != nil {
		return err
	}
	if len(invocation.Input) == 0 {
		return errors.New("claim did not resolve the install input")
	}
	_, err = h.invoke("install", invocation.Input)
	return err
}

func (h workflow) recover() error {
	if err := h.complete("outcome-unknown", "unknown", nil); err != nil {
		return err
	}
	marker, err := h.invoke("verify", map[string]any{"marker": h.marker})
	if err != nil {
		return err
	}
	if marker != "installed\n" {
		return fmt.Errorf("expected one install marker, got %q", marker)
	}
	if err := h.complete("record-result", "succeeded", marker); err != nil {
		return err
	}
	var run struct{ Attributes struct{ State string } }
	if err := h.db.Call("get_vertex", ledger.VertexRef{Namespace: workflowNamespace, ID: "run/" + runID}, &run); err != nil {
		return err
	}
	if run.Attributes.State != "completed" {
		return fmt.Errorf("unexpected recovered run state %q", run.Attributes.State)
	}
	return nil
}

func (h workflow) complete(id, outcome string, output any) error {
	event := map[string]any{"work_id": workID, "claim_id": claimID, "attempt": 1, "outcome": outcome}
	if output != nil {
		event["output"] = output
	}
	_, err := h.apply("complete", id, event)
	return err
}

func (h workflow) apply(kind, id string, event map[string]any) (agenda.TransitionResult, error) {
	var snapshot json.RawMessage
	if err := h.db.Call("snapshot", map[string]any{"namespace": workflowNamespace}, &snapshot); err != nil {
		return agenda.TransitionResult{}, err
	}
	event["kind"], event["id"], event["run_id"] = kind, id, runID
	proposal, err := h.engine.Transition(snapshot, event)
	if err != nil {
		return proposal, err
	}
	// This single-writer demo expects every event to be fresh. An application
	// handles revision conflicts by resnapshotting and reevaluating the event.
	if len(proposal.Transaction) == 0 || string(proposal.Transaction) == "null" {
		return proposal, fmt.Errorf("event %s proposed no fresh transaction", id)
	}
	var commit ledger.Commit
	if err := h.db.Call("apply", map[string]any{"transaction": proposal.Transaction}, &commit); err != nil {
		return proposal, err
	}
	if commit.Replayed {
		return proposal, fmt.Errorf("event %s replayed a previous commit", id)
	}
	return proposal, nil
}

func (h workflow) invoke(operation string, payload any) (string, error) {
	var response pledge.Response
	if err := h.graph.Call("call", map[string]any{
		"call":       map[string]any{"contract": contract, "operation": operation, "payload": payload},
		"timeout_ms": 5000,
	}, &response); err != nil {
		return "", err
	}
	if response.Error != nil {
		return "", response.Error
	}
	var marker string
	err := json.Unmarshal(response.Payload, &marker)
	return marker, err
}
