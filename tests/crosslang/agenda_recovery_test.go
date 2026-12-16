package crosslang_test

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	sealer "github.com/webong/ext/pkg/ext-go/cgoengine/pledge/packages"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"

	graphledger "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/host/store"
	"github.com/webong/ext/pkg/ext-go/engine/plugin"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
	"github.com/webong/ext/pkg/ext-go/wasm"
)

const (
	agendaNamespace    = "ext.workflow"
	agendaSystemFacts  = "ext.system"
	agendaFixtureHost  = "agenda-fixture-host"
	agendaRun          = "pilot"
	agendaRunVertex    = "run/" + agendaRun
	agendaInstallWork  = "work/pilot/install"
	agendaInstallClaim = "install-claim"
	agendaCrashDir     = "EXT_AGENDA_TEST_CRASH_DIR"
	agendaStoreBackend = "EXT_AGENDA_TEST_STORE_BACKEND"
	agendaReviewDigest = "EXT_AGENDA_TEST_REVIEW_DIGEST"
	agendaCrashExit    = 86
	agendaWASIArtifact = "guest.wasm"
	agendaMarkerName   = "installed"
)

var agendaRecoveryContract = plugin.ContractRef{Name: "agenda.recovery", Version: "v1"}

func TestAgendaPluginRecovery(t *testing.T) {
	testAgendaRecovery(t, false)
}

func TestAgendaWASIRecovery(t *testing.T) {
	testAgendaRecovery(t, true)
}

func testAgendaRecovery(t *testing.T, wasi bool) {
	t.Helper()
	agenda := graphLibrary(t, "EXT_AGENDA_LIBRARY", "ext_agenda").Library()
	pluginLib := graphLibrary(t, "EXT_PLEDGE_LIBRARY", "ext_pledge")
	ledger := graphLibrary(t, "EXT_LEDGER_LIBRARY", "ext_ledger")
	if root := os.Getenv(agendaCrashDir); root != "" {
		backend := os.Getenv(agendaStoreBackend)
		if backend != "file" && backend != "sqlite" {
			t.Fatalf("invalid crash runner store backend %q", backend)
		}
		pilot := openAgendaPilot(t, agenda, pluginLib, ledger, root, backend, os.Getenv(agendaReviewDigest), wasi)
		pilot.runUntilCrash(t, pluginLib, ledger)
		// Simulate a lost caller after the external effect and before its result is durable.
		// The process exits with native Plugin and Ledger handles still open.
		os.Exit(agendaCrashExit)
	}
	for _, backend := range []string{"file", "sqlite"} {
		t.Run(backend, func(t *testing.T) {
			checkAgendaPluginRecovery(t, agenda, pluginLib, ledger, backend, wasi)
		})
	}
}

func checkAgendaPluginRecovery(t *testing.T, agenda *library.Object, pluginLib, ledger *library.Described, backend string, wasi bool) {
	t.Helper()
	if backend == "sqlite" {
		probe, err := openAgendaStore(ledger, t.TempDir(), backend)
		if err != nil {
			var code *library.CodeError
			if errors.As(err, &code) && code.Name == "unsupported" {
				t.Skip("the native Ledger library does not include SQLite")
			}
			t.Fatal(err)
		}
		if err := probe.Close(); err != nil {
			t.Fatal(err)
		}
	}

	root := t.TempDir()
	packageDir := filepath.Join(root, "package")
	for _, dir := range []string{packageDir, filepath.Join(root, "scratch")} {
		if err := os.Mkdir(dir, 0700); err != nil {
			t.Fatal(err)
		}
	}
	if wasi {
		// Precreate the single file exposed for writes by the WASI fixture mount.
		// Its empty contents mean no install has happened.
		if err := os.WriteFile(filepath.Join(root, agendaMarkerName), nil, 0600); err != nil {
			t.Fatal(err)
		}
	}
	buildAgendaRecoveryGuest(t, packageDir, wasi)
	var digest string
	graphCall(t, pluginLib.Library(), "directory_digest", map[string]any{"root": packageDir}, &digest)

	self, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	testName, _, _ := strings.Cut(t.Name(), "/")
	crash := exec.CommandContext(t.Context(), self, "-test.run=^"+testName+"$")
	crash.Env = append(os.Environ(), agendaCrashDir+"="+root, agendaStoreBackend+"="+backend, agendaReviewDigest+"="+digest)
	crash.WaitDelay = 5 * time.Second
	output, err := crash.CombinedOutput()
	var exit *exec.ExitError
	if !errors.As(err, &exit) || exit.ExitCode() != agendaCrashExit {
		t.Fatalf("runner did not exit at the crash point: %v\n%s", err, output)
	}

	pilot := openAgendaPilot(t, agenda, pluginLib, ledger, root, backend, digest, wasi)
	pilot.expectState(t, agendaInstallWork, "claimed")
	beforeResume := pilot.checkSharedGraph(t, "running")
	pilot.complete(t, agendaInstallWork, agendaInstallClaim, "unknown")
	pilot.expectState(t, agendaInstallWork, "unknown")
	pilot.expectState(t, agendaRunVertex, "blocked")
	resumed := pilot.changes(t, beforeResume)
	if len(resumed) != 1 || resumed[0].Cursor != beforeResume+1 {
		t.Fatalf("first resumed commit did not extend the existing graph history: %+v", resumed)
	}
	if run := agendaChangeVertex(t, resumed[0], agendaNamespace, agendaRunVertex, agendaNamespace+"/run"); run.Attributes["state"] != "blocked" {
		t.Fatalf("resumed change did not block the unresolved install: %+v", run.Attributes)
	}
	var ready struct{ Steps []string }
	graphCall(t, pilot.agenda, "ready", map[string]any{"snapshot": pilot.snapshot(t), "run_id": agendaRun}, &ready)
	if len(ready.Steps) != 0 {
		t.Fatalf("ambiguous install left runnable work: %v", ready.Steps)
	}
	graphCode(t, "changed", pilot.agenda.Call("transition", map[string]any{
		"snapshot": pilot.snapshot(t), "event": map[string]any{
			"kind": "claim", "id": "claim-install-after-crash", "run_id": agendaRun,
			"work_id": agendaInstallWork, "claim_id": "recovery-claim",
		},
	}, nil))
	proof := pilot.invoke(t, "detect", "")
	if !proof.Installed || proof.Marker != agendaInstallWork+"\n" {
		t.Fatalf("read-only recovery did not find the original install: %+v", proof)
	}
	pilot.complete(t, agendaInstallWork, agendaInstallClaim, "succeeded")
	pilot.expectState(t, agendaInstallWork, "succeeded")
	pilot.expectState(t, "work/pilot/verify", "pending")
	pilot.apply(t, pilot.snapshot(t), "claim", "claim-verify", map[string]any{
		"work_id": "work/pilot/verify", "claim_id": "verify-claim",
	})
	verified := pilot.dispatch(t, "work/pilot/verify", "verify-claim")
	if !verified.Installed || verified.Marker != agendaInstallWork+"\n" {
		t.Fatalf("verification did not find exactly one install: %+v", verified)
	}
	pilot.complete(t, "work/pilot/verify", "verify-claim", "succeeded")
	pilot.checkSharedGraph(t, "completed")

	// Retirement removes the finished run through the real store and keeps the
	// shared definition and the package facts it referenced.
	provider := pilot.checkInstallProvider(t)
	pilot.apply(t, pilot.snapshot(t), "retire", "retire", map[string]any{})
	var after struct {
		Vertices []struct{ ID string }
		Edges    []struct{ ID string }
	}
	graphCall(t, pilot.ledger, "snapshot", map[string]any{"namespace": agendaNamespace}, &after)
	for _, record := range append(after.Vertices, after.Edges...) {
		if !strings.HasPrefix(record.ID, "definition/") && !strings.HasPrefix(record.ID, "step/") &&
			!strings.HasPrefix(record.ID, "has-step/") && !strings.HasPrefix(record.ID, "requires/") {
			t.Fatalf("retired run left %s in %s", record.ID, agendaNamespace)
		}
	}
	if len(after.Vertices) == 0 {
		t.Fatal("retirement removed the shared definition")
	}
	graphCall(t, pilot.ledger, "get_vertex", provider, nil)
}

func buildAgendaRecoveryGuest(t *testing.T, packageDir string, wasi bool) {
	t.Helper()
	name := "guest"
	switch {
	case wasi:
		name = agendaWASIArtifact
	case runtime.GOOS == "windows":
		name += ".exe"
	}
	binary := filepath.Join(packageDir, name)
	build := exec.CommandContext(t.Context(), "go", "build", "-o", binary, "./testdata/agenda-guest")
	if wasi {
		build.Env = append(build.Environ(), "GOOS=wasip1", "GOARCH=wasm", "CGO_ENABLED=0")
	}
	if output, err := build.CombinedOutput(); err != nil {
		t.Fatalf("build recovery guest: %v\n%s", err, output)
	}
	contracts := []plugin.Contract{{ContractRef: agendaRecoveryContract,
		Operations: []plugin.Operation{{Name: "detect"}, {Name: "install"}, {Name: "verify"}}}}
	var manifest packagekit.Manifest
	var err error
	if wasi {
		manifest, err = sealer.SourceManifest("agenda/fixture", "", contracts, packageDir, []string{name})
		manifest.Entrypoints = []packagekit.Entrypoint{{
			Name: "main", Runtime: wasm.Profile().Name, Artifact: name, Protocols: []string{plugin.APIVersion},
		}}
	} else {
		manifest, err = sealer.ExecutableManifest("agenda/fixture", "", contracts, binary)
	}
	if err != nil {
		t.Fatal(err)
	}
	if err := store.WriteManifest(packageDir, manifest); err != nil {
		t.Fatal(err)
	}
}

type agendaPilot struct {
	agenda   *library.Object
	ledger   *library.Object
	graph    *library.Object
	marker   string
	manifest packagekit.Manifest
}

func openAgendaStore(ledger *library.Described, root, backend string) (*library.Object, error) {
	name := "ledger"
	if backend == "sqlite" {
		name = "ledger.db"
	}
	return ledger.Open("store", map[string]any{"backend": backend, "path": filepath.Join(root, name)}, nil)
}

func openAgendaPilot(t *testing.T, agenda *library.Object, pluginLib, ledger *library.Described, root, backend, digest string, wasi bool) agendaPilot {
	t.Helper()
	db, err := openAgendaStore(ledger, root, backend)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { db.Close() })
	packageDir := filepath.Join(root, "package")
	data, err := os.ReadFile(filepath.Join(packageDir, store.ManifestName))
	if err != nil {
		t.Fatal(err)
	}
	var manifest packagekit.Manifest
	if err := json.Unmarshal(data, &manifest); err != nil {
		t.Fatal(err)
	}
	row := map[string]any{"manifest": manifest}
	marker := filepath.Join(root, agendaMarkerName)
	var handlers library.Handlers
	if wasi {
		row["binding"] = map[string]string{"host": wasm.Profile().Name, "digest": digest}
		handlers = openAgendaWASIGuest(t, pluginLib, manifest.Descriptor.Identity, root, digest)
		marker = agendaMarkerName
	} else {
		row["directory"] = packageDir
	}
	graph, err := pluginLib.Open("execution_graph", map[string]any{
		"packages":  []any{row},
		"root":      map[string]any{"identity": manifest.Descriptor.Identity, "contract": agendaRecoveryContract},
		"os":        runtime.GOOS,
		"arch":      runtime.GOARCH,
		"temp_root": filepath.Join(root, "scratch"),
	}, handlers)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { graph.Close() })
	graphCall(t, graph, "start", map[string]any{
		"reviews":    []any{map[string]any{"identity": manifest.Descriptor.Identity, "digest": digest}},
		"timeout_ms": 5000,
	}, nil)
	return agendaPilot{agenda: agenda, ledger: db, graph: graph, marker: marker, manifest: manifest}
}

// The fixture's WASI guest can read its manifest and write only its marker.
// Open flushes marker writes on the host before reporting a successful install.
type agendaWASIFS struct{ root *os.Root }

func (f agendaWASIFS) Open(name string) (fs.File, error) {
	switch name {
	case agendaMarkerName:
		return f.root.OpenFile(name, os.O_RDWR|os.O_APPEND|os.O_SYNC, 0)
	case ".", "package/" + store.ManifestName:
		return f.root.Open(name)
	default:
		return nil, fs.ErrNotExist
	}
}

func openAgendaWASIGuest(t *testing.T, pluginLib *library.Described, identity plugin.Identity, root, review string) library.Handlers {
	t.Helper()
	packageDir := filepath.Join(root, "package")
	var digest string
	graphCall(t, pluginLib.Library(), "directory_digest", map[string]any{"root": packageDir}, &digest)
	if digest != review {
		t.Fatalf("WASI guest digest %q differs from reviewed digest %q", digest, review)
	}
	module, err := os.ReadFile(filepath.Join(packageDir, agendaWASIArtifact))
	if err != nil {
		t.Fatal(err)
	}
	mount, err := os.OpenRoot(root)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { mount.Close() })
	ctx, cancel := context.WithTimeout(t.Context(), 30*time.Second)
	defer cancel()
	guest, err := wasm.Open(ctx, module, wasm.Options{FS: agendaWASIFS{root: mount}, Stderr: os.Stderr})
	if err != nil {
		t.Fatal(err)
	}
	closeWASIWhenDone(t, guest)
	decode := func(data json.RawMessage) (plugin.Request, error) {
		var event struct {
			Identity plugin.Identity
			Request  plugin.Request
		}
		if err := json.Unmarshal(data, &event); err != nil {
			return plugin.Request{}, err
		}
		if event.Identity != identity {
			return plugin.Request{}, fmt.Errorf("unexpected WASI provider %v", event.Identity)
		}
		return event.Request, nil
	}
	return library.Handlers{
		"backend_connect": func(data json.RawMessage) (any, error) {
			if _, err := decode(data); err != nil {
				return nil, err
			}
			ctx, cancel := context.WithTimeout(t.Context(), 5*time.Second)
			defer cancel()
			return guest.Handshake(ctx)
		},
		"backend_invoke": func(data json.RawMessage) (any, error) {
			request, err := decode(data)
			if err != nil {
				return nil, err
			}
			ctx, cancel := context.WithDeadline(t.Context(), request.Deadline)
			defer cancel()
			return guest.Invoke(ctx, request)
		},
	}
}

func (p agendaPilot) runUntilCrash(t *testing.T, pluginLib, ledger *library.Described) {
	t.Helper()
	var schema json.RawMessage
	graphCall(t, p.agenda, "schema", nil, &schema)
	graphCall(t, p.ledger, "register", map[string]any{"schema": schema}, nil)
	var projection struct{ Schema, Transaction json.RawMessage }
	graphCall(t, pluginLib.Library(), "package.graph", map[string]any{
		"packages": []packagekit.Manifest{p.manifest}, "os": runtime.GOOS, "arch": runtime.GOARCH,
	}, &projection)
	graphCall(t, p.ledger, "register", map[string]any{"schema": projection.Schema}, nil)
	graphCall(t, p.ledger, "apply", map[string]any{"transaction": projection.Transaction}, nil)
	var packages graphledger.Transaction
	if err := json.Unmarshal(projection.Transaction, &packages); err != nil || packages.Namespace != packageGraphNamespace ||
		len(packages.Vertices) != 1 || packages.Vertices[0].Kind != packageGraphNamespace+"/package" {
		t.Fatalf("expected the fixture package vertex: %s (%v)", projection.Transaction, err)
	}
	packageRef := map[string]any{"namespace": packages.Namespace, "id": packages.Vertices[0].ID}

	contract := agendaRecoveryContract.Name + "/" + agendaRecoveryContract.Version
	p.apply(t, p.snapshot(t), "start", "start", map[string]any{"definition": map[string]any{
		"id": "installer", "version": "1",
		"steps": []any{
			map[string]any{"id": "detect", "kind": "invoke", "contract": contract, "operation": "detect"},
			map[string]any{"id": "approval", "kind": "wait", "signal": "approval", "requires": []string{"detect"}},
			map[string]any{"id": "install", "kind": "invoke", "contract": contract, "operation": "install", "requires": []string{"approval"}},
			map[string]any{"id": "verify", "kind": "invoke", "contract": contract, "operation": "verify", "requires": []string{"install"}},
		},
	}})
	p.observeHost(t, ledger)
	p.apply(t, p.snapshot(t), "claim", "claim-detect", map[string]any{
		"work_id": "work/pilot/detect", "claim_id": "detect-claim", "package": packageRef,
	})
	if result := p.dispatch(t, "work/pilot/detect", "detect-claim"); result.Installed {
		t.Fatalf("fixture already installed: %+v", result)
	}
	p.complete(t, "work/pilot/detect", "detect-claim", "succeeded")
	p.expectState(t, "work/pilot/approval", "waiting")
	graphCode(t, "not_found", p.ledger.Call("get_vertex", map[string]any{"namespace": agendaNamespace, "id": agendaInstallWork}, nil))
	p.apply(t, p.snapshot(t), "signal", "approval", map[string]any{
		"work_id": "work/pilot/approval", "signal": "approval", "outcome": "succeeded",
	})
	p.expectState(t, agendaInstallWork, "pending")

	snapshot := p.snapshot(t)
	stale := p.transition(t, snapshot, "claim", "claim-install-competing", map[string]any{
		"work_id": agendaInstallWork, "claim_id": "competing-claim", "package": packageRef,
	})
	claim := p.apply(t, snapshot, "claim", "claim-install", map[string]any{
		"work_id": agendaInstallWork, "claim_id": agendaInstallClaim, "package": packageRef,
	})
	graphCode(t, "changed", p.ledger.Call("apply", map[string]any{"transaction": stale}, nil))
	if result := p.dispatch(t, agendaInstallWork, agendaInstallClaim); !result.Installed || result.Marker != agendaInstallWork+"\n" {
		t.Fatalf("installer did not perform the test side effect: %+v", result)
	}
	if !p.commit(t, claim) {
		t.Fatal("Ledger treated the repeated install claim as a fresh commit")
	}
	p.checkSharedGraph(t, "running")
}

func (p agendaPilot) observeHost(t *testing.T, ledger *library.Described) {
	t.Helper()
	recorder, err := ledger.Open("recorder", map[string]any{
		"store": p.ledger.Handle(),
		"environment": map[string]any{
			"now": "2026-03-04T05:06:07Z", "hostname": agendaFixtureHost, "os": "linux",
			"architecture": "amd64", "working_directory": "/", "host_environment": "agenda-fixture",
		},
	}, nil)
	if err != nil {
		t.Fatal(err)
	}
	defer recorder.Close()
	graphCall(t, recorder, "record", map[string]any{
		"operation": "observe_host", "input": map[string]any{"shells": []any{}},
	}, nil)
}

func (p agendaPilot) snapshot(t *testing.T) json.RawMessage {
	t.Helper()
	var snapshot json.RawMessage
	graphCall(t, p.ledger, "snapshot", map[string]any{"namespace": agendaNamespace}, &snapshot)
	return snapshot
}

func (p agendaPilot) transition(t *testing.T, snapshot json.RawMessage, kind, id string, event map[string]any) json.RawMessage {
	t.Helper()
	event["kind"], event["id"], event["run_id"] = kind, id, agendaRun
	var result struct{ Transaction json.RawMessage }
	graphCall(t, p.agenda, "transition", map[string]any{"snapshot": snapshot, "event": event}, &result)
	if len(result.Transaction) == 0 || string(result.Transaction) == "null" {
		t.Fatalf("event %s produced no transaction", id)
	}
	return result.Transaction
}

func (p agendaPilot) apply(t *testing.T, snapshot json.RawMessage, kind, id string, event map[string]any) json.RawMessage {
	t.Helper()
	transaction := p.transition(t, snapshot, kind, id, event)
	if p.commit(t, transaction) {
		t.Fatalf("unexpected replay for fresh event %s", id)
	}
	return transaction
}

func (p agendaPilot) commit(t *testing.T, transaction json.RawMessage) bool {
	t.Helper()
	var commit graphledger.Commit
	graphCall(t, p.ledger, "apply", map[string]any{"transaction": transaction}, &commit)
	return commit.Replayed
}

func (p agendaPilot) complete(t *testing.T, work, claim, outcome string) {
	t.Helper()
	p.apply(t, p.snapshot(t), "complete", claim+"-"+outcome, map[string]any{
		"work_id": work, "claim_id": claim, "outcome": outcome,
	})
}

func (p agendaPilot) expectState(t *testing.T, vertex, state string) {
	t.Helper()
	if record := p.record(t, vertex); record.State != state {
		t.Fatalf("%s state = %q, want %q", vertex, record.State, state)
	}
}

type agendaPilotRecord struct {
	State     string
	ClaimID   string `json:"claim_id"`
	Contract  string
	Operation string
}

func (p agendaPilot) record(t *testing.T, vertex string) agendaPilotRecord {
	t.Helper()
	var record struct{ Attributes agendaPilotRecord }
	graphCall(t, p.ledger, "get_vertex", map[string]any{"namespace": agendaNamespace, "id": vertex}, &record)
	return record.Attributes
}

func (p agendaPilot) checkInstallProvider(t *testing.T) graphledger.VertexRef {
	t.Helper()
	var edges []struct{ To string }
	graphCall(t, p.ledger, "query_edges", map[string]any{"query": map[string]any{
		"namespace": agendaNamespace, "type": agendaNamespace + "/invokes", "from": agendaInstallWork, "limit": 2,
	}}, &edges)
	if len(edges) != 1 {
		t.Fatalf("install should link to one package reference: %v", edges)
	}
	var ref struct {
		Kind       string
		Attributes struct {
			Reference graphledger.VertexRef
		}
	}
	graphCall(t, p.ledger, "get_vertex", map[string]any{"namespace": agendaNamespace, "id": edges[0].To}, &ref)
	packageRef := ref.Attributes.Reference
	if ref.Kind != agendaNamespace+"/package-ref" || packageRef.Namespace != packageGraphNamespace || packageRef.ID == "" {
		t.Fatalf("install points to an invalid Plugin package reference: %+v", ref)
	}
	var provider struct {
		Namespace, ID, Kind string
		Attributes          struct{ Identity plugin.Identity }
	}
	graphCall(t, p.ledger, "get_vertex", packageRef, &provider)
	if provider.Namespace != packageRef.Namespace || provider.ID != packageRef.ID || provider.Kind != packageGraphNamespace+"/package" ||
		provider.Attributes.Identity != p.manifest.Descriptor.Identity {
		t.Fatalf("install claim linked to the wrong provider: %+v", provider)
	}
	return packageRef
}

func (p agendaPilot) changes(t *testing.T, after uint64) []graphledger.Change {
	t.Helper()
	var changes []graphledger.Change
	graphCall(t, p.ledger, "changes", map[string]any{"after": after, "limit": 64}, &changes)
	return changes
}

func (p agendaPilot) checkSharedGraph(t *testing.T, runState string) uint64 {
	t.Helper()
	p.expectState(t, agendaRunVertex, runState)
	packageRef := p.checkInstallProvider(t)
	changes := p.changes(t, 0)
	if len(changes) < 4 {
		t.Fatalf("missing Plugin, Workflow, and Ledger changes: %+v", changes)
	}
	revisions := make(map[string]uint64)
	for i, change := range changes {
		if change.Cursor != uint64(i+1) {
			t.Fatalf("change %d has cursor %d, want %d", i, change.Cursor, i+1)
		}
		revisions[change.Namespace]++
		if change.Revision != revisions[change.Namespace] {
			t.Fatalf("change at cursor %d has %s revision %d, want %d", change.Cursor, change.Namespace, change.Revision, revisions[change.Namespace])
		}
	}
	agendaChangeVertex(t, changes[0], packageGraphNamespace, packageRef.ID, packageGraphNamespace+"/package")
	agendaChangeVertex(t, changes[1], agendaNamespace, agendaRunVertex, agendaNamespace+"/run")
	machine := agendaChangeVertex(t, changes[2], agendaSystemFacts, "machine/local", agendaSystemFacts+"/machine")
	if machine.Attributes["hostname"] != agendaFixtureHost || machine.Provenance.Operation != "host-observed" {
		t.Fatalf("unexpected Ledger recorder observation: %+v", machine)
	}
	latest := changes[len(changes)-1]
	if run := agendaChangeVertex(t, latest, agendaNamespace, agendaRunVertex, agendaNamespace+"/run"); run.Attributes["state"] != runState {
		t.Fatalf("latest Workflow change has run state %v, want %s", run.Attributes["state"], runState)
	}
	for _, namespace := range []string{packageGraphNamespace, agendaNamespace, agendaSystemFacts} {
		var snapshot graphledger.Snapshot
		graphCall(t, p.ledger, "snapshot", map[string]any{"namespace": namespace}, &snapshot)
		if snapshot.Namespace != namespace || snapshot.Cursor != latest.Cursor || snapshot.Revision != revisions[namespace] {
			t.Fatalf("snapshot of %s has namespace %s, cursor %d, and revision %d (want cursor %d and revision %d)",
				namespace, snapshot.Namespace, snapshot.Cursor, snapshot.Revision, latest.Cursor, revisions[namespace])
		}
	}
	var definitionLink, observationLink graphledger.Edge
	graphCall(t, p.ledger, "get_edge", graphledger.EdgeRef{Namespace: agendaNamespace, ID: "instance-of/" + agendaRun}, &definitionLink)
	if definitionLink.From != agendaRunVertex || definitionLink.To != "definition/installer/1" || definitionLink.Type != agendaNamespace+"/instance-of" {
		t.Fatalf("unexpected Workflow definition link: %+v", definitionLink)
	}
	graphCall(t, p.ledger, "get_edge", graphledger.EdgeRef{Namespace: agendaSystemFacts, ID: "machine-host-inventory/shells"}, &observationLink)
	if observationLink.From != "machine/local" || observationLink.To != "host-inventory/shells" || observationLink.Type != agendaSystemFacts+"/has-host-inventory" {
		t.Fatalf("unexpected Ledger observation link: %+v", observationLink)
	}
	return latest.Cursor
}

func agendaChangeVertex(t *testing.T, change graphledger.Change, namespace, id, kind string) graphledger.Vertex {
	t.Helper()
	if change.Namespace != namespace {
		t.Fatalf("change at cursor %d has namespace %s, want %s", change.Cursor, change.Namespace, namespace)
	}
	for _, vertex := range change.Vertices {
		if vertex.Namespace == namespace && vertex.ID == id && vertex.Kind == kind {
			return vertex
		}
	}
	t.Fatalf("change at cursor %d lacks %s/%s of kind %s", change.Cursor, namespace, id, kind)
	return graphledger.Vertex{}
}

func (p agendaPilot) dispatch(t *testing.T, work, claim string) agendaPilotResponse {
	t.Helper()
	record := p.record(t, work)
	if record.State != "claimed" || record.ClaimID != claim || record.Contract != agendaRecoveryContract.Name+"/"+agendaRecoveryContract.Version {
		t.Fatalf("%s has no matching claim for fixture dispatch: %+v", work, record)
	}
	return p.invoke(t, record.Operation, work)
}

type agendaPilotResponse struct {
	Installed bool
	Marker    string
}

func (p agendaPilot) invoke(t *testing.T, operation, work string) agendaPilotResponse {
	t.Helper()
	var response plugin.Response
	graphCall(t, p.graph, "call", map[string]any{
		"call": map[string]any{
			"contract":  agendaRecoveryContract,
			"operation": operation,
			"payload":   map[string]any{"marker": p.marker, "work_id": work},
		},
		"timeout_ms": 5000,
	}, &response)
	if response.Error != nil {
		t.Fatal(response.Error)
	}
	var result agendaPilotResponse
	if err := json.Unmarshal(response.Payload, &result); err != nil {
		t.Fatal(err)
	}
	return result
}
