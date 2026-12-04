package pkgcmd

import (
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"runtime"
	"time"

	"github.com/webong/ext/cmd/ext/internal/nativelib"
	"github.com/webong/ext/cmd/ext/internal/nativeplugin"
	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

const packageGraphUsage = "ext package graph migrate --store <path> [--backend=file|sqlite]"

type packageGraphMigration struct {
	CopiedVertices      uint64 `json:"copied_vertices"`
	CopiedEdges         uint64 `json:"copied_edges"`
	RewrittenReferences uint64 `json:"rewritten_references"`
	RemovedVertices     uint64 `json:"removed_vertices"`
	RemovedEdges        uint64 `json:"removed_edges"`
}

func packageGraph(args []string, stdout, stderr io.Writer) int {
	if len(args) == 1 && (args[0] == "help" || args[0] == "--help" || args[0] == "-h") {
		fmt.Fprintln(stdout, "usage:", packageGraphUsage)
		return 0
	}
	if len(args) == 0 || args[0] != "migrate" {
		fmt.Fprintln(stderr, "usage:", packageGraphUsage)
		return 2
	}
	flags := flag.NewFlagSet("ext package graph migrate", flag.ContinueOnError)
	flags.SetOutput(stderr)
	flags.Usage = func() {
		fmt.Fprintln(flags.Output(), "usage:", packageGraphUsage)
		flags.PrintDefaults()
	}
	path := flags.String("store", "", "existing Ledger directory or SQLite database path")
	backend := flags.String("backend", "file", "Ledger backend (file or sqlite)")
	if err := flags.Parse(args[1:]); errors.Is(err, flag.ErrHelp) {
		return 0
	} else if err != nil {
		return 2
	}
	if flags.NArg() != 0 || *path == "" || (*backend != "file" && *backend != "sqlite") {
		flags.Usage()
		return 2
	}
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Minute)
	defer cancel()
	result, err := migratePackageGraph(ctx, *backend, *path)
	if err == nil {
		err = json.NewEncoder(stdout).Encode(result)
	}
	if err != nil {
		fmt.Fprintln(stderr, "ext: package graph migrate:", err)
		return 1
	}
	return 0
}

func migratePackageGraph(ctx context.Context, backend, path string) (out packageGraphMigration, resultErr error) {
	info, err := os.Stat(path)
	if err != nil {
		return out, err
	}
	if backend == "file" && !info.IsDir() {
		return out, fmt.Errorf("file Ledger path %q must be a directory", path)
	}
	if backend == "sqlite" && (!info.Mode().IsRegular() || info.Size() == 0) {
		return out, fmt.Errorf("SQLite Ledger path %q must be a nonempty regular file", path)
	}

	engine, err := nativeplugin.Open()
	if err != nil {
		return out, err
	}
	var projection struct{ Schema ledger.Schema }
	if err := engine.Library().Call("package.graph", map[string]any{
		"packages": []packagekit.Manifest{}, "os": runtime.GOOS, "arch": runtime.GOARCH,
	}, &projection); err != nil {
		return out, err
	}
	if projection.Schema.Namespace != "ext.package" {
		return out, fmt.Errorf("the installed Plugin library projects %q, expected ext.package", projection.Schema.Namespace)
	}
	native, err := nativelib.Open(nativelib.Ledger)
	if err != nil {
		return out, err
	}
	lib, err := ledger.Bind(native)
	if err != nil {
		return out, err
	}
	openStore := func(backend string) (*library.Object, error) {
		timeout, err := migrationTimeout(ctx)
		if err != nil {
			return nil, err
		}
		return lib.Objects().Open("store", map[string]any{"backend": backend, "path": path, "timeout_ms": timeout}, nil)
	}
	if backend == "file" {
		// A read-only open distinguishes an existing store from an empty
		// directory without creating a Ledger in the supplied directory.
		reader, err := openStore("reader")
		if err != nil {
			return out, fmt.Errorf("open existing Ledger %q: %w", path, err)
		}
		if err := reader.Close(); err != nil {
			return out, err
		}
	}
	db, err := openStore(backend)
	if err != nil {
		return out, fmt.Errorf("open Ledger %q: %w", path, err)
	}
	defer func() { resultErr = errors.Join(resultErr, db.Close()) }()
	timeout, err := migrationTimeout(ctx)
	if err != nil {
		return out, err
	}
	err = db.Call("migrate_namespace", map[string]any{
		"from": "ext.plugin", "schema": projection.Schema, "timeout_ms": timeout,
	}, &out)
	return out, err
}

func migrationTimeout(ctx context.Context) (int64, error) {
	if err := ctx.Err(); err != nil {
		return 0, err
	}
	deadline, ok := ctx.Deadline()
	if !ok {
		return 0, nil
	}
	remaining := time.Until(deadline)
	if remaining <= 0 {
		return 0, context.DeadlineExceeded
	}
	return int64((remaining + time.Millisecond - 1) / time.Millisecond), nil
}
