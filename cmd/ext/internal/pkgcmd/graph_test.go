package pkgcmd

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/webong/ext/cmd/ext/internal/nativelib"
	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
)

func TestPackageGraphMigrationArguments(t *testing.T) {
	tests := []struct {
		name string
		args []string
		code int
	}{
		{name: "graph help", args: []string{"help"}},
		{name: "migration help", args: []string{"migrate", "--help"}},
		{name: "missing subcommand", code: 2},
		{name: "missing store path", args: []string{"migrate"}, code: 2},
		{name: "unknown backend", args: []string{"migrate", "--store", "existing", "--backend=memory"}, code: 2},
		{name: "unexpected argument", args: []string{"migrate", "--store", "existing", "extra"}, code: 2},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			var stdout, stderr bytes.Buffer
			code := (Manager{}).Run(append([]string{"graph"}, tt.args...), &stdout, &stderr)
			if code != tt.code || !strings.Contains(stdout.String()+stderr.String(), packageGraphUsage) {
				t.Fatalf("unexpected exit %d with stdout %q, stderr %q", code, stdout.String(), stderr.String())
			}
		})
	}
}

func TestPackageGraphMigrationNeedsExistingPath(t *testing.T) {
	path := filepath.Join(t.TempDir(), "missing")
	for _, backend := range []string{"file", "sqlite"} {
		t.Run(backend, func(t *testing.T) {
			var stdout, stderr bytes.Buffer
			code := (Manager{}).Run([]string{"graph", "migrate", "--store", path, "--backend", backend}, &stdout, &stderr)
			if code != 1 || stdout.Len() != 0 || !strings.Contains(stderr.String(), filepath.Base(path)) {
				t.Fatalf("unexpected exit %d with stdout %q, stderr %q", code, stdout.String(), stderr.String())
			}
			if _, err := os.Stat(path); !os.IsNotExist(err) {
				t.Fatalf("migration created the missing store path: %v", err)
			}
		})
	}
}

func TestPackageGraphMigrationNative(t *testing.T) {
	if os.Getenv(nativelib.Plugin.Env) == "" || os.Getenv(nativelib.Ledger.Env) == "" {
		t.Skip("requires EXT_PLUGIN_LIBRARY and EXT_LEDGER_LIBRARY")
	}
	native, err := nativelib.Open(nativelib.Ledger)
	if err != nil {
		t.Fatal(err)
	}
	lib, err := ledger.Bind(native)
	if err != nil {
		t.Fatal(err)
	}
	for _, backend := range []string{"file", "sqlite"} {
		t.Run(backend, func(t *testing.T) {
			ctx := t.Context()
			path := filepath.Join(t.TempDir(), "ledger")
			db, err := lib.OpenStore(ctx, backend, path, ledger.Options{})
			if backend == "sqlite" && ledger.Code(err) == "unsupported" {
				t.Skip("Ledger was built without SQLite")
			}
			if err != nil {
				t.Fatal(err)
			}
			defer db.Close()
			const source = "ext.plugin"
			if err := db.Register(ctx, ledger.Schema{Namespace: source, Version: "1", Kinds: []string{source + "/package"}}); err != nil {
				t.Fatal(err)
			}
			vertex := ledger.Vertex{ID: "example", Kind: source + "/package", Attributes: map[string]any{
				"identity": map[string]string{"id": "example/fixture", "revision": "r1"},
			}}
			if _, err := db.Apply(ctx, ledger.Transaction{Namespace: source, Vertices: []ledger.Vertex{vertex}}); err != nil {
				t.Fatal(err)
			}
			if err := db.Close(); err != nil {
				t.Fatal(err)
			}
			run := func() (int, string, string) {
				var stdout, stderr bytes.Buffer
				code := (Manager{}).Run([]string{"graph", "migrate", "--store", path, "--backend", backend}, &stdout, &stderr)
				return code, stdout.String(), stderr.String()
			}
			for _, want := range []packageGraphMigration{{CopiedVertices: 1, RemovedVertices: 1}, {}} {
				code, stdout, stderr := run()
				var got packageGraphMigration
				if err := json.Unmarshal([]byte(stdout), &got); err != nil || code != 0 || stderr != "" || got != want {
					t.Fatalf("wanted %+v, got exit %d with stdout %q, stderr %q, decode error %v", want, code, stdout, stderr, err)
				}
			}
			db, err = lib.OpenStore(ctx, backend, path, ledger.Options{})
			if err != nil {
				t.Fatal(err)
			}
			defer db.Close()
			if fact, err := db.GetVertex(ctx, "ext.package", vertex.ID); err != nil || fact.Kind != "ext.package/package" {
				t.Fatalf("canonical package fact = %+v, error = %v", fact, err)
			}
			vertex.Labels = map[string]string{"fixture": "conflict"}
			if _, err := db.Apply(ctx, ledger.Transaction{Namespace: source, Vertices: []ledger.Vertex{vertex}}); err != nil {
				t.Fatal(err)
			}
			code, stdout, stderr := run()
			if code != 1 || stdout != "" || !strings.Contains(stderr, "migrate_namespace: exists") {
				t.Fatalf("conflicting migration returned exit %d with stdout %q, stderr %q", code, stdout, stderr)
			}
		})
	}
}
