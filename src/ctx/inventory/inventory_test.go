package inventory

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"reflect"
	"sort"
	"strings"
	"testing"
	"time"

	native "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	ledger "github.com/webong/ext/pkg/ext-go/engine/ledger"
	contract "github.com/webong/ext/src/ctx/system/service/inventory"
)

// stores opens a memory and a file store of the C ledger, or skips without EXT_LEDGER_LIBRARY.
func stores(t *testing.T) map[string]func() *native.NativeStore {
	t.Helper()
	path := os.Getenv("EXT_LEDGER_LIBRARY")
	if path == "" {
		t.Skip("requires EXT_LEDGER_LIBRARY")
	}
	lib, err := library.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	bound, err := native.Bind(lib)
	if err != nil {
		t.Fatal(err)
	}
	open := func(kind, location string) *native.NativeStore {
		store, err := bound.OpenStore(context.Background(), kind, location, native.Options{})
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { store.Close() })
		return store
	}
	return map[string]func() *native.NativeStore{
		"memory": func() *native.NativeStore { return open("memory", "") },
		"file":   func() *native.NativeStore { return open("file", filepath.Join(t.TempDir(), "ledger")) },
	}
}

type publicationCases struct {
	Publication []struct {
		Name  string `json:"name"`
		Steps []struct {
			Report  json.RawMessage  `json:"report"`
			Failed  string           `json:"failed"`
			Code    *string          `json:"code"`
			State   contract.Stored  `json:"state"`
			Removed contract.Removed `json:"removed"`
		} `json:"steps"`
	} `json:"publication"`
}

func fixtureFile(t *testing.T) string {
	t.Helper()
	if dir := os.Getenv("EXT_SYSTEM_TESTDATA"); dir != "" {
		return filepath.Join(dir, "inventory", "v1", "cases.json")
	}
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		candidate := filepath.Join(dir, "tests", "fixtures", "system", "inventory", "v1", "cases.json")
		if _, err := os.Stat(candidate); err == nil {
			return candidate
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Skip("tests/fixtures/system is not available")
		}
		dir = parent
	}
}

// TestPublicationFixturesOnTheLedger runs every publication sequence through Scan on the C
// ledger: each step's report is what the installer prints, and a failed step is a run that
// times out.
func TestPublicationFixturesOnTheLedger(t *testing.T) {
	var cases publicationCases
	data, err := os.ReadFile(fixtureFile(t))
	if err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal(data, &cases); err != nil {
		t.Fatal(err)
	}
	for storeName, open := range stores(t) {
		for _, tc := range cases.Publication {
			t.Run(storeName+"/"+tc.Name, func(t *testing.T) {
				store := open()
				installer := "homebrew"
				for i, step := range tc.Steps {
					before := state(t, store, installer)
					run := func(ctx context.Context, _ string) ([]byte, error) {
						if step.Failed == "timeout" {
							<-ctx.Done()
							return nil, ctx.Err()
						}
						return step.Report, nil
					}
					results := scanWithTimeout(store, run, installer, step.Failed == "timeout")
					result := results[0]
					if result.Err != nil {
						t.Fatalf("step %d: %v", i, result.Err)
					}
					wantCode := ""
					if step.Code != nil {
						wantCode = *step.Code
					}
					if result.Code != wantCode || (wantCode == "") != (result.Status == StatusOK) {
						t.Fatalf("step %d: run %+v, want code %q", i, result.Run, wantCode)
					}
					after := state(t, store, installer)
					if !reflect.DeepEqual(after, normalState(step.State)) {
						t.Fatalf("step %d: state %s, want %s", i, show(after), show(normalState(step.State)))
					}
					if got, want := removed(before, after), normalRemoved(step.Removed); !reflect.DeepEqual(got, want) {
						t.Fatalf("step %d: removed %s, want %s", i, show(got), show(want))
					}
					view, err := Read(context.Background(), store, installer)
					if err != nil || !view.Scanned || view.LastRun == nil || view.LastRun.Code != wantCode {
						t.Fatalf("step %d: view %+v, %v", i, view.LastRun, err)
					}
				}
			})
		}
	}
}

// scanWithTimeout runs one Scan; a run meant to time out gets a context that is already short.
func scanWithTimeout(store Store, run Runner, installer string, timeout bool) []Result {
	ctx := context.Background()
	if timeout {
		short := run
		run = func(ctx context.Context, name string) ([]byte, error) {
			ctx, cancel := context.WithTimeout(ctx, time.Millisecond)
			defer cancel()
			out, err := short(ctx, name)
			if errors.Is(err, context.DeadlineExceeded) {
				return nil, timeoutError{}
			}
			return out, err
		}
	}
	return Scan(ctx, store, run, []string{installer}, func() time.Time { return time.Date(2026, 12, 3, 12, 0, 0, 0, time.UTC) })
}

type timeoutError struct{}

func (timeoutError) Error() string    { return "installer timed out" }
func (timeoutError) CodeName() string { return "timeout" }

// state projects what the ledger holds into the fixtures' stored form.
func state(t *testing.T, store Store, installer string) contract.Stored {
	t.Helper()
	view, err := Read(context.Background(), store, installer)
	if err != nil {
		t.Fatal(err)
	}
	out := contract.Stored{Scopes: map[string]contract.StoredScope{}}
	for _, scope := range view.Scopes {
		stored := contract.StoredScope{Coverage: scope.Coverage.State, ObservedAt: scope.ObservedAt, Installations: map[string]string{}, Instances: []string{}}
		for _, item := range scope.Installations {
			stored.Installations[item.ID] = item.Version
		}
		for _, item := range scope.Instances {
			stored.Instances = append(stored.Instances, item.ID)
		}
		out.Scopes[scope.ID] = stored
	}
	return out
}

func normalState(in contract.Stored) contract.Stored {
	out := contract.Stored{Scopes: map[string]contract.StoredScope{}}
	for id, scope := range in.Scopes {
		if scope.Installations == nil {
			scope.Installations = map[string]string{}
		}
		if scope.Instances == nil {
			scope.Instances = []string{}
		}
		out.Scopes[id] = scope
	}
	return out
}

func removed(before, after contract.Stored) contract.Removed {
	var out contract.Removed
	for id, scope := range before.Scopes {
		next, still := after.Scopes[id]
		if !still {
			out.Scopes = append(out.Scopes, id)
		}
		for installation := range scope.Installations {
			if _, kept := next.Installations[installation]; !kept {
				out.Installations = append(out.Installations, contract.ScopedID{Scope: id, ID: installation})
			}
		}
		for _, instance := range scope.Instances {
			if !contains(next.Instances, instance) {
				out.Instances = append(out.Instances, contract.ScopedID{Scope: id, ID: instance})
			}
		}
	}
	return normalRemoved(out)
}

func normalRemoved(in contract.Removed) contract.Removed {
	sort.Strings(in.Scopes)
	if len(in.Scopes) == 0 {
		in.Scopes = nil
	}
	for _, list := range [][]contract.ScopedID{in.Installations, in.Instances} {
		sort.Slice(list, func(i, j int) bool { return list[i].Scope+"\x00"+list[i].ID < list[j].Scope+"\x00"+list[j].ID })
	}
	if len(in.Installations) == 0 {
		in.Installations = nil
	}
	if len(in.Instances) == 0 {
		in.Instances = nil
	}
	return in
}

func contains(list []string, value string) bool {
	for _, item := range list {
		if item == value {
			return true
		}
	}
	return false
}

func show(v any) string {
	data, _ := json.Marshal(v)
	return string(data)
}

// TestGraphShape checks the namespace, the keys and the edges a report leaves in the ledger.
func TestGraphShape(t *testing.T) {
	store := stores(t)["memory"]()
	report := []byte(`{"version":1,"scopes":[{"id":"default","kind":"environment","coverage":{"state":"complete"},"observed_at":"2026-12-03T10:00:00Z"}],
		"installations":[{"id":"image/sha256:4a1f0c","scope":"default","kind":"image","package":"postgres","version":"sha256:4a1f0c"}],
		"instances":[{"id":"container/db","scope":"default","kind":"container","installation":"image/sha256:4a1f0c","state":"running"},
		             {"id":"container/old","scope":"default","kind":"container","state":"stopped"}]}`)
	results := Scan(context.Background(), store, func(context.Context, string) ([]byte, error) { return report, nil }, []string{"docker"}, nil)
	if results[0].Status != StatusOK || results[0].Err != nil {
		t.Fatalf("%+v", results[0])
	}
	snapshot, err := store.Snapshot(context.Background(), "ext.inventory.docker")
	if err != nil {
		t.Fatal(err)
	}
	ids := map[string]string{}
	for _, vertex := range snapshot.Vertices {
		ids[vertex.ID] = strings.TrimPrefix(vertex.Kind, "ext.inventory.docker/")
	}
	want := map[string]string{
		"installer":                            "installer",
		contract.ScopeKey("docker", "default"): "scope",
		contract.InstallationKey("docker", "default", "image/sha256:4a1f0c"): "installation",
		contract.InstanceKey("docker", "default", "container/db"):            "instance",
		contract.InstanceKey("docker", "default", "container/old"):           "instance",
	}
	if !reflect.DeepEqual(ids, want) {
		t.Fatalf("vertices %v, want %v", ids, want)
	}
	types := map[string]int{}
	for _, edge := range snapshot.Edges {
		types[strings.TrimPrefix(edge.Type, "ext.inventory.docker/")]++
	}
	if types["in-scope"] != 3 || types["instance-of"] != 1 || len(snapshot.Edges) != 4 {
		t.Fatalf("edges %v", types)
	}
}

func TestNamespace(t *testing.T) {
	store := stores(t)["memory"]()
	namespace := func(name string) string {
		t.Helper()
		got, schema, err := store.InventoryNamespace(context.Background(), name)
		if err != nil || schema.Namespace != got {
			t.Fatal(got, schema.Namespace, err)
		}
		return got
	}
	if got := namespace("homebrew"); got != "ext.inventory.homebrew" {
		t.Fatal(got)
	}
	if got := namespace("docker_desktop"); !strings.HasPrefix(got, "ext.inventory.x-") || len(got) != len("ext.inventory.x-")+32 {
		t.Fatal(got)
	}
	if namespace("a_b") == namespace("a-b") {
		t.Fatal("names collide")
	}
}

// TestRunFailures checks that a run that fails, or prints something that is not a report,
// is recorded with its code and never published as an empty inventory.
func TestRunFailures(t *testing.T) {
	store := stores(t)["memory"]()
	good := []byte(`{"version":1,"scopes":[{"id":"prefix","kind":"system","coverage":{"state":"complete"},"observed_at":"2026-12-03T10:00:00Z"}],
		"installations":[{"id":"formula/a","scope":"prefix","kind":"formula","package":"a"}]}`)
	cases := []struct {
		name string
		run  Runner
		code string
	}{
		{"exit", func(context.Context, string) ([]byte, error) { return nil, errors.New("exit status 1") }, "io"},
		{"not JSON", func(context.Context, string) ([]byte, error) { return []byte("brew: command not found"), nil }, "invalid"},
		{"too large", func(context.Context, string) ([]byte, error) { return make([]byte, contract.MaxReportBytes+1), nil }, "too_large"},
	}
	if r := Scan(context.Background(), store, func(context.Context, string) ([]byte, error) { return good, nil }, []string{"homebrew"}, nil); r[0].Status != StatusOK {
		t.Fatalf("%+v", r[0])
	}
	for _, tc := range cases {
		r := Scan(context.Background(), store, tc.run, []string{"homebrew"}, nil)
		if r[0].Status != StatusFailed || r[0].Code != tc.code || r[0].Err != nil {
			t.Fatalf("%s: %+v", tc.name, r[0])
		}
		view, err := Read(context.Background(), store, "homebrew")
		if err != nil || len(view.Scopes) != 1 || len(view.Scopes[0].Installations) != 1 || view.LastRun.Code != tc.code {
			t.Fatalf("%s: view %s, %v", tc.name, show(view), err)
		}
	}
}

func TestNeverScanned(t *testing.T) {
	view, err := Read(context.Background(), stores(t)["memory"](), "nvm")
	if err != nil || view.Scanned || view.LastRun != nil || len(view.Scopes) != 0 {
		t.Fatalf("%+v, %v", view, err)
	}
}

var _ Store = (*native.NativeStore)(nil)
var _ = ledger.Schema{}
