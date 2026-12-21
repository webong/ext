package crosslang_test

import (
	"errors"
	"path/filepath"
	"reflect"
	"testing"
	"time"

	graphledger "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

const (
	legacyPackageGraphNamespace = "ext.plugin"
	migrationWorkflowNamespace  = "ext.workflow"
)

type namespaceMigrationResult struct {
	CopiedVertices      int `json:"copied_vertices"`
	CopiedEdges         int `json:"copied_edges"`
	RewrittenReferences int `json:"rewritten_references"`
	RemovedVertices     int `json:"removed_vertices"`
	RemovedEdges        int `json:"removed_edges"`
}

func TestExtGraphPackageNamespaceMigration(t *testing.T) {
	ledger := graphLibrary(t, "EXT_LEDGER_LIBRARY", "ext_ledger")
	for _, backend := range []string{"file", "sqlite"} {
		t.Run(backend, func(t *testing.T) {
			for _, phase := range []string{"fresh", "resume-copy", "resume-references"} {
				t.Run(phase, func(t *testing.T) { checkPackageNamespaceMigration(t, ledger, backend, phase) })
			}
		})
	}
}

func checkPackageNamespaceMigration(t *testing.T, ledger *library.Described, backend, phase string) {
	t.Helper()
	path := t.TempDir()
	if backend == "sqlite" {
		path = filepath.Join(path, "ledger.db")
	}
	open := func(singleRecord bool) *library.Object {
		t.Helper()
		config := map[string]any{"backend": backend, "path": path}
		if singleRecord {
			config["options"] = map[string]int{"max_transaction_records": 1}
		}
		db, err := ledger.Open("store", config, nil)
		if err != nil {
			var code *library.CodeError
			if backend == "sqlite" && errors.As(err, &code) && code.Name == "unsupported" {
				t.Skip("the native Ledger library does not include SQLite")
			}
			t.Fatal(err)
		}
		return db
	}
	db := open(false)
	defer func() { db.Close() }()
	oldSchema := migrationPackageSchema(legacyPackageGraphNamespace)
	newSchema := migrationPackageSchema(packageGraphNamespace)
	graphCall(t, db, "register", map[string]any{"schema": oldSchema}, nil)
	graphCall(t, db, "register", map[string]any{"schema": graphledger.Schema{Namespace: migrationWorkflowNamespace, Version: "1"}}, nil)
	graphCall(t, db, "apply", map[string]any{"transaction": migrationPackageFacts(legacyPackageGraphNamespace)}, nil)
	old := migrationSnapshot(t, db, legacyPackageGraphNamespace)
	canonical := migrationPackageFacts(packageGraphNamespace)
	if phase != "fresh" {
		graphCall(t, db, "register", map[string]any{"schema": newSchema}, nil)
		published := canonical
		if phase == "resume-copy" {
			published.Vertices, published.Edges = canonical.Vertices[1:], nil
		}
		graphCall(t, db, "apply", map[string]any{"transaction": published}, nil)
	}
	workflow := migrationWorkflowFacts(phase == "resume-references")
	graphCall(t, db, "apply", map[string]any{"transaction": workflow}, nil)
	workBefore := migrationSnapshot(t, db, migrationWorkflowNamespace)
	historyBefore := migrationChanges(t, db, "", 0)
	if err := db.Close(); err != nil {
		t.Fatal(err)
	}
	db = open(true)
	input := map[string]any{"from": legacyPackageGraphNamespace, "schema": newSchema}
	var result namespaceMigrationResult
	graphCall(t, db, "migrate_namespace", input, &result)
	want := namespaceMigrationResult{CopiedVertices: 2, CopiedEdges: 1, RewrittenReferences: 3, RemovedVertices: 2, RemovedEdges: 1}
	switch phase {
	case "resume-copy":
		want.CopiedVertices--
	case "resume-references":
		want.CopiedVertices, want.CopiedEdges = 0, 0
		want.RewrittenReferences--
	}
	if result != want {
		t.Fatalf("namespace migration result = %+v, want %+v", result, want)
	}
	if err := db.Close(); err != nil {
		t.Fatal(err)
	}
	db = open(false)
	retired := migrationSnapshot(t, db, legacyPackageGraphNamespace)
	if len(retired.Vertices) != 0 || len(retired.Edges) != 0 || retired.Revision <= old.Revision {
		t.Fatalf("source live records were not retired: %+v", retired)
	}
	destination := migrationSnapshot(t, db, packageGraphNamespace)
	if len(destination.Vertices) != 2 || len(destination.Edges) != 1 {
		t.Fatalf("destination package graph is incomplete: %+v", destination)
	}
	for i, vertex := range destination.Vertices {
		want := canonical.Vertices[i]
		if vertex.Namespace != packageGraphNamespace || vertex.ID != want.ID || vertex.Kind != want.Kind ||
			!reflect.DeepEqual(vertex.Attributes, want.Attributes) || !reflect.DeepEqual(vertex.Labels, want.Labels) ||
			vertex.Provenance != want.Provenance || !vertex.CreatedAt.Equal(want.CreatedAt) {
			t.Fatalf("package vertex was not preserved: %+v, want %+v", vertex, want)
		}
	}
	edge, wantEdge := destination.Edges[0], canonical.Edges[0]
	if edge.Namespace != packageGraphNamespace || edge.ID != wantEdge.ID || edge.Type != wantEdge.Type ||
		edge.From != wantEdge.From || edge.To != wantEdge.To || !reflect.DeepEqual(edge.Attributes, wantEdge.Attributes) {
		t.Fatalf("dependency edge was not preserved: %+v, want %+v", edge, wantEdge)
	}
	workAfter := migrationSnapshot(t, db, migrationWorkflowNamespace)
	if len(workAfter.Vertices) != 3 || len(workAfter.Edges) != 1 {
		t.Fatalf("workflow records changed shape: %+v", workAfter)
	}
	for i, vertex := range workAfter.Vertices {
		switch vertex.ID {
		case "consumer-ref":
			checkMigratedReference(t, vertex.Attributes, "consumer")
		case "provider-ref":
			checkMigratedReference(t, vertex.Attributes, "provider")
			if vertex.Attributes["note"] != legacyPackageGraphNamespace ||
				!reflect.DeepEqual(vertex.Attributes["nested"], workBefore.Vertices[i].Attributes["nested"]) {
				t.Fatalf("migration rewrote user attributes: %+v", vertex.Attributes)
			}
			if phase == "resume-references" && !reflect.DeepEqual(vertex, workBefore.Vertices[i]) {
				t.Fatalf("migration changed an already migrated reference: %+v", vertex)
			}
		case "system-ref":
			if !reflect.DeepEqual(vertex, workBefore.Vertices[i]) {
				t.Fatalf("unrelated reference changed: %+v", vertex)
			}
		default:
			t.Fatalf("unexpected workflow vertex: %+v", vertex)
		}
	}
	checkMigratedReference(t, workAfter.Edges[0].Attributes, "consumer")
	changes := migrationChanges(t, db, "", 0)
	if len(changes) < len(historyBefore) || !reflect.DeepEqual(changes[:len(historyBefore)], historyBefore) {
		t.Fatalf("migration rewrote graph history: before=%v after=%v", historyBefore, changes)
	}
	stages := []string{migrationWorkflowNamespace, legacyPackageGraphNamespace}
	if phase != "resume-references" {
		stages = []string{packageGraphNamespace, migrationWorkflowNamespace, legacyPackageGraphNamespace}
	}
	commits := migrationChanges(t, db, "", workBefore.Cursor)
	checkNamespaceMigrationOrder(t, commits, stages)
	for _, change := range commits {
		if len(change.Vertices)+len(change.Edges)+len(change.DeletedVertices)+len(change.DeletedEdges) != 1 {
			t.Fatalf("migration exceeded its one-record transaction budget: %+v", change)
		}
	}
	result = namespaceMigrationResult{}
	graphCall(t, db, "migrate_namespace", input, &result)
	if (result != namespaceMigrationResult{}) || migrationSnapshot(t, db, packageGraphNamespace).Cursor != destination.Cursor {
		t.Fatalf("replayed migration wrote more records: %+v", result)
	}
	oldSchema.Kinds = []string{legacyPackageGraphNamespace + "/other"}
	oldSchema.Relationships = nil
	graphCode(t, "exists", db.Call("register", map[string]any{"schema": oldSchema}, nil))
}

func TestExtGraphPackageNamespaceMigrationConflict(t *testing.T) {
	ledger := graphLibrary(t, "EXT_LEDGER_LIBRARY", "ext_ledger")
	for _, kind := range []string{"vertex", "edge"} {
		t.Run(kind, func(t *testing.T) {
			db, err := ledger.Open("store", map[string]any{"backend": "file", "path": t.TempDir()}, nil)
			if err != nil {
				t.Fatal(err)
			}
			defer db.Close()
			oldSchema := migrationPackageSchema(legacyPackageGraphNamespace)
			newSchema := migrationPackageSchema(packageGraphNamespace)
			graphCall(t, db, "register", map[string]any{"schema": oldSchema}, nil)
			graphCall(t, db, "register", map[string]any{"schema": newSchema}, nil)
			graphCall(t, db, "register", map[string]any{"schema": graphledger.Schema{Namespace: migrationWorkflowNamespace, Version: "1"}}, nil)
			graphCall(t, db, "apply", map[string]any{"transaction": migrationPackageFacts(legacyPackageGraphNamespace)}, nil)
			graphCall(t, db, "apply", map[string]any{"transaction": migrationWorkflowFacts(false)}, nil)
			destination := migrationPackageFacts(packageGraphNamespace)
			if kind == "vertex" {
				destination.Vertices[0].Attributes = map[string]any{"identity": "different"}
			} else {
				destination.Edges[0].Attributes = map[string]any{"operation": "different"}
			}
			graphCall(t, db, "apply", map[string]any{"transaction": destination}, nil)
			scopes := []string{legacyPackageGraphNamespace, packageGraphNamespace, migrationWorkflowNamespace}
			before := make([]graphledger.Snapshot, len(scopes))
			for i, ns := range scopes {
				before[i] = migrationSnapshot(t, db, ns)
			}
			graphCode(t, "exists", db.Call("migrate_namespace", map[string]any{"from": oldSchema.Namespace, "schema": newSchema}, nil))
			for i, ns := range scopes {
				if after := migrationSnapshot(t, db, ns); !reflect.DeepEqual(after, before[i]) {
					t.Fatalf("migration conflict changed %s: before=%+v after=%+v", ns, before[i], after)
				}
			}
		})
	}
}

func TestExtGraphPackageNamespaceMigrationConcurrent(t *testing.T) {
	ledger := graphLibrary(t, "EXT_LEDGER_LIBRARY", "ext_ledger")
	config := map[string]any{"backend": "file", "path": t.TempDir()}
	handles := make([]*library.Object, 2)
	for i := range handles {
		db, err := ledger.Open("store", config, nil)
		if err != nil {
			t.Fatal(err)
		}
		defer db.Close()
		handles[i] = db
	}
	db := handles[0]
	graphCall(t, db, "register", map[string]any{"schema": migrationPackageSchema(legacyPackageGraphNamespace)}, nil)
	graphCall(t, db, "register", map[string]any{"schema": graphledger.Schema{Namespace: migrationWorkflowNamespace, Version: "1"}}, nil)
	from := migrationPackageFacts(legacyPackageGraphNamespace)
	from.Vertices, from.Edges = from.Vertices[:1], nil
	graphCall(t, db, "apply", map[string]any{"transaction": from}, nil)
	workflow := migrationWorkflowFacts(false)
	workflow.Vertices, workflow.Edges = workflow.Vertices[:1], nil
	graphCall(t, db, "apply", map[string]any{"transaction": workflow}, nil)
	startCursor := migrationSnapshot(t, db, migrationWorkflowNamespace).Cursor
	request := map[string]any{"from": legacyPackageGraphNamespace, "schema": migrationPackageSchema(packageGraphNamespace), "timeout_ms": 10000}

	type attempt struct {
		result namespaceMigrationResult
		err    error
	}
	started := make(chan struct{}, len(handles))
	start := make(chan struct{})
	done := make(chan attempt, len(handles))
	for _, handle := range handles {
		go func() {
			started <- struct{}{}
			<-start
			var a attempt
			a.err = handle.Call("migrate_namespace", request, &a.result)
			done <- a
		}()
	}
	for range handles {
		<-started
	}
	close(start)
	var total namespaceMigrationResult
	for range handles {
		a := <-done
		if a.err != nil {
			t.Errorf("concurrent migration: %v", a.err)
		}
		total.CopiedVertices += a.result.CopiedVertices
		total.CopiedEdges += a.result.CopiedEdges
		total.RewrittenReferences += a.result.RewrittenReferences
		total.RemovedVertices += a.result.RemovedVertices
		total.RemovedEdges += a.result.RemovedEdges
	}
	want := namespaceMigrationResult{CopiedVertices: 1, RewrittenReferences: 1, RemovedVertices: 1}
	if total != want {
		t.Fatalf("concurrent migrations applied duplicate or missing writes: %+v, want %+v", total, want)
	}
	changes := migrationChanges(t, db, "", startCursor)
	if len(changes) != 3 {
		t.Fatalf("concurrent migrations appended %d commits, want 3", len(changes))
	}
	checkNamespaceMigrationOrder(t, changes, []string{packageGraphNamespace, migrationWorkflowNamespace, legacyPackageGraphNamespace})
	for i, change := range changes {
		if change.Cursor != startCursor+uint64(i)+1 {
			t.Fatalf("unexpected migration cursor %d at change %d from %d", change.Cursor, i, startCursor)
		}
	}
	if after := migrationSnapshot(t, handles[1], legacyPackageGraphNamespace); len(after.Vertices) != 0 || len(after.Edges) != 0 {
		t.Fatalf("concurrent migrations left the source live: %+v", after)
	}
}

func TestExtGraphPackageNamespaceMigrationReferenceOnly(t *testing.T) {
	ledger := graphLibrary(t, "EXT_LEDGER_LIBRARY", "ext_ledger")
	db, err := ledger.Open("store", map[string]any{"backend": "file", "path": t.TempDir()}, nil)
	if err != nil {
		t.Fatal(err)
	}
	defer db.Close()
	graphCall(t, db, "register", map[string]any{"schema": graphledger.Schema{Namespace: migrationWorkflowNamespace, Version: "1"}}, nil)
	workflow := migrationWorkflowFacts(false)
	workflow.Vertices, workflow.Edges = workflow.Vertices[:1], nil
	graphCall(t, db, "apply", map[string]any{"transaction": workflow}, nil)
	before := migrationSnapshot(t, db, migrationWorkflowNamespace)
	newSchema := migrationPackageSchema(packageGraphNamespace)
	graphCode(t, "invalid", db.Call("migrate_namespace", map[string]any{"from": legacyPackageGraphNamespace + "\x00ignored", "schema": newSchema}, nil))
	if after := migrationSnapshot(t, db, migrationWorkflowNamespace); !reflect.DeepEqual(after, before) {
		t.Fatalf("malformed namespace changed records: before=%+v after=%+v", before, after)
	}

	input := map[string]any{"from": legacyPackageGraphNamespace, "schema": newSchema}
	var result namespaceMigrationResult
	graphCall(t, db, "migrate_namespace", input, &result)
	if want := (namespaceMigrationResult{RewrittenReferences: 1}); result != want {
		t.Fatalf("reference-only migration = %+v, want %+v", result, want)
	}
	after := migrationSnapshot(t, db, migrationWorkflowNamespace)
	if len(after.Vertices) != 1 || after.Cursor != before.Cursor+1 {
		t.Fatalf("reference-only migration did not commit one update: %+v", after)
	}
	checkMigratedReference(t, after.Vertices[0].Attributes, "consumer")
	destination := migrationSnapshot(t, db, packageGraphNamespace)
	if len(destination.Vertices) != 0 || len(destination.Edges) != 0 {
		t.Fatalf("reference-only migration fabricated package facts: %+v", destination)
	}
	newSchema.Kinds, newSchema.Relationships = nil, nil
	graphCode(t, "exists", db.Call("register", map[string]any{"schema": newSchema}, nil))
	result = namespaceMigrationResult{}
	graphCall(t, db, "migrate_namespace", input, &result)
	if (result != namespaceMigrationResult{}) || migrationSnapshot(t, db, migrationWorkflowNamespace).Cursor != after.Cursor {
		t.Fatalf("reference-only replay wrote more graph records: %+v", result)
	}
}

func migrationPackageSchema(namespace string) graphledger.Schema {
	kind := namespace + "/package"
	return graphledger.Schema{Namespace: namespace, Version: "1", Kinds: []string{kind},
		Relationships: []graphledger.Relationship{{Type: namespace + "/requires", From: kind, To: kind}}}
}

func migrationPackageFacts(namespace string) graphledger.Transaction {
	created := time.Date(2026, 11, 1, 8, 0, 0, 0, time.UTC)
	return graphledger.Transaction{Namespace: namespace,
		Vertices: []graphledger.Vertex{
			{ID: "consumer", Kind: namespace + "/package", CreatedAt: created, Labels: map[string]string{"team": "workflows"},
				Attributes: map[string]any{"identity": map[string]any{"id": "test/consumer", "version": "1.0.0"}},
				Provenance: graphledger.Provenance{Source: "migration-fixture", Operation: "package.graph", At: created}},
			{ID: "provider", Kind: namespace + "/package", CreatedAt: created,
				Attributes: map[string]any{"identity": map[string]any{"id": "test/provider", "version": "1.0.0"}}},
		},
		Edges: []graphledger.Edge{{ID: "dependency", Type: namespace + "/requires", From: "consumer", To: "provider",
			Attributes: map[string]any{"operation": "echo"}}},
	}
}

func migrationWorkflowFacts(resume bool) graphledger.Transaction {
	providerNamespace := legacyPackageGraphNamespace
	if resume {
		providerNamespace = packageGraphNamespace
	}
	return graphledger.Transaction{Namespace: migrationWorkflowNamespace,
		Vertices: []graphledger.Vertex{
			{ID: "consumer-ref", Kind: migrationWorkflowNamespace + "/package-ref",
				Attributes: map[string]any{"reference": graphledger.VertexRef{Namespace: legacyPackageGraphNamespace, ID: "consumer"}}},
			{ID: "provider-ref", Kind: migrationWorkflowNamespace + "/package-ref", Attributes: map[string]any{
				"reference": graphledger.VertexRef{Namespace: providerNamespace, ID: "provider"}, "note": legacyPackageGraphNamespace,
				"nested": map[string]any{"reference": graphledger.VertexRef{Namespace: legacyPackageGraphNamespace, ID: "consumer"}},
			}},
			{ID: "system-ref", Kind: migrationWorkflowNamespace + "/package-ref",
				Attributes: map[string]any{"reference": graphledger.VertexRef{Namespace: "ext.system", ID: "provider"}}},
		},
		Edges: []graphledger.Edge{{ID: "invocation", Type: migrationWorkflowNamespace + "/invokes", From: "consumer-ref", To: "provider-ref",
			Attributes: map[string]any{"reference": graphledger.VertexRef{Namespace: legacyPackageGraphNamespace, ID: "consumer"}}}},
	}
}

func migrationSnapshot(t *testing.T, db *library.Object, namespace string) graphledger.Snapshot {
	t.Helper()
	var snapshot graphledger.Snapshot
	graphCall(t, db, "snapshot", map[string]string{"namespace": namespace}, &snapshot)
	return snapshot
}

func migrationChanges(t *testing.T, db *library.Object, namespace string, after uint64) []graphledger.Change {
	t.Helper()
	var changes []graphledger.Change
	graphCall(t, db, "changes", map[string]any{"namespace": namespace, "after": after, "limit": 64}, &changes)
	return changes
}

func checkMigratedReference(t *testing.T, attrs map[string]any, id string) {
	t.Helper()
	ref, ok := attrs["reference"].(map[string]any)
	if !ok || ref["namespace"] != packageGraphNamespace || ref["id"] != id {
		t.Fatalf("reference = %v, want %s/%s", ref, packageGraphNamespace, id)
	}
}

func checkNamespaceMigrationOrder(t *testing.T, changes []graphledger.Change, want []string) {
	t.Helper()
	var phases []string
	for _, change := range changes {
		if len(phases) == 0 || phases[len(phases)-1] != change.Namespace {
			phases = append(phases, change.Namespace)
		}
	}
	if !reflect.DeepEqual(phases, want) {
		t.Fatalf("migration changes = %v, want phases %v", changes, want)
	}
}
