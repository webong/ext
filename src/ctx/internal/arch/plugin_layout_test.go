package arch_test

import (
	"go/parser"
	"go/token"
	"io/fs"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"testing"
)

// pkg/ext-go is a tree of modules, not one module. Each heavy part is its own
// module so an application imports only what it needs:
//
//	engine      shared plugin and ledger contracts, guest authoring and the legacy Go oracle
//	cgoengine   the existing plugin API: linked C or the default shared native host
//	c2goengine  the C engine's portable core translated to Go; needs engine
//	wasm        the engine binding for pkg/ext-go/core/wasm; needs engine and src/ctx/web
//	hashicorp   the RPC backend uses the engine contracts
//	yaegi       the Go source interpreter backend; needs engine and yaegi only, never cgoengine
//	core        the wasm contract; standard library only
//	cengine     the C side: library opens the built copy purego needs, cguest exchanges bytes
//	            with C ABI guests; its guest and ledger bindings consume the engine contracts
//	(umbrella)  pkg/ext-go itself, the one module that may require them all
const pluginPrefix = "github.com/webong/ext/pkg/ext-go"

// A module's allowed requirements among the repository's own modules.
var pluginRequires = map[string][]string{
	"pkg/ext-go/engine":     {},
	"pkg/ext-go/cgoengine":  {"pkg/ext-go/engine", "pkg/ext-go/cengine"},
	"pkg/ext-go/c2goengine": {"pkg/ext-go/engine", "pkg/ext-go/cengine"},
	"pkg/ext-go/wasm":       {"pkg/ext-go/core", "pkg/ext-go/engine"},
	"pkg/ext-go/hashicorp":  {"pkg/ext-go/engine"},
	"pkg/ext-go/yaegi":      {"pkg/ext-go/engine"},
	"pkg/ext-go/core":       {},
	"pkg/ext-go/cengine":    {"pkg/ext-go/engine"},
	"pkg/ext-go":            {"pkg/ext-go/engine", "pkg/ext-go/cgoengine", "pkg/ext-go/c2goengine", "pkg/ext-go/wasm", "pkg/ext-go/hashicorp", "pkg/ext-go/cengine"},
}

var requireLine = regexp.MustCompile(`(?m)^\s*(?:require\s+)?(github\.com/webong/ext/\S+)\s+v\S+`)

func TestPluginGoModulesRequireOnlyTheirParts(t *testing.T) {
	root := repoRoot(t)
	for dir, allowed := range pluginRequires {
		data, err := os.ReadFile(filepath.Join(root, dir, "go.mod"))
		if err != nil {
			t.Fatalf("%s: %v", dir, err)
		}
		okay := map[string]bool{}
		for _, a := range allowed {
			okay["github.com/webong/ext/"+a] = true
		}
		var got []string
		for _, m := range requireLine.FindAllStringSubmatch(string(data), -1) {
			if strings.HasPrefix(m[1], "github.com/webong/ext/") && !okay[m[1]] {
				got = append(got, m[1])
			}
		}
		sort.Strings(got)
		if len(got) > 0 {
			t.Errorf("%s: go.mod requires %v; it may require only %v", dir, got, allowed)
		}
	}
}

// Runtime backends and CTN's provider bridges reach the engine module and
// nothing of the C engine. A wazero, gRPC, or CTN bridge user needs no C toolchain.
func TestBackendsNeverImportTheCEngine(t *testing.T) {
	root := repoRoot(t)
	for _, dir := range []string{"pkg/ext-go/wasm", "pkg/ext-go/hashicorp", "pkg/ext-go/yaegi", "pkg/ext-go/cengine", "pkg/ext-go/core", "src/ctn/inference", "src/ctn/model", "src/ctn/perception", "src/ctn/realtime"} {
		forbidden := []string{pluginPrefix + "/cgoengine", pluginPrefix + "/c2goengine", pluginPrefix + "/plugin", pluginPrefix}
		err := filepath.WalkDir(filepath.Join(root, dir), func(path string, entry fs.DirEntry, walkErr error) error {
			if walkErr != nil || entry.IsDir() || filepath.Ext(path) != ".go" {
				return walkErr
			}
			file, err := parser.ParseFile(token.NewFileSet(), path, nil, parser.ImportsOnly)
			if err != nil {
				return err
			}
			for _, imp := range file.Imports {
				name, _ := strconv.Unquote(imp.Path.Value)
				for _, f := range forbidden {
					if name == f || strings.HasPrefix(name, f+"/") && f != pluginPrefix {
						rel, _ := filepath.Rel(root, path)
						t.Errorf("%s imports %s; a backend uses the engine contracts and portable helpers, never C driver bindings", filepath.ToSlash(rel), name)
					}
				}
			}
			return nil
		})
		if err != nil {
			t.Fatal(err)
		}
	}
}

// pkg/ext-go/yaegi interprets guests in the host process, so what it links is
// what every interpreted guest runs beside: the engine, the standard library
// and yaegi itself, nothing else.
func TestYaegiBackendRequiresOnlyYaegi(t *testing.T) {
	root := repoRoot(t)
	data, err := os.ReadFile(filepath.Join(root, "pkg/ext-go/yaegi/go.mod"))
	if err != nil {
		t.Fatal(err)
	}
	var got []string
	for _, line := range strings.Split(string(data), "\n") {
		fields := strings.Fields(strings.TrimPrefix(strings.TrimSpace(line), "require "))
		if len(fields) < 2 || !strings.HasPrefix(fields[1], "v") || !strings.Contains(fields[0], ".") {
			continue
		}
		if fields[0] != "github.com/traefik/yaegi" && fields[0] != pluginPrefix+"/engine" {
			got = append(got, fields[0])
		}
	}
	if len(got) > 0 {
		t.Errorf("pkg/ext-go/yaegi requires %v; it may require only engine and github.com/traefik/yaegi", got)
	}
}

// The portable plugin engine, which owns the shared plugin contracts, uses only the standard library.
func TestPluginEngineUsesOnlyTheStandardLibrary(t *testing.T) {
	root := repoRoot(t)
	err := filepath.WalkDir(filepath.Join(root, "pkg/ext-go/engine/plugin"), func(path string, entry fs.DirEntry, walkErr error) error {
		if walkErr != nil {
			return walkErr
		}
		if entry.IsDir() {
			if entry.Name() == "testdata" {
				return filepath.SkipDir // fixtures, including guests that import backends
			}
			if _, err := os.Stat(filepath.Join(path, "go.mod")); err == nil && path != filepath.Join(root, "pkg/ext-go/engine") {
				return filepath.SkipDir // a nested module has its own rules
			}
			return nil
		}
		if filepath.Ext(path) != ".go" {
			return nil
		}
		file, err := parser.ParseFile(token.NewFileSet(), path, nil, parser.ImportsOnly)
		if err != nil {
			return err
		}
		for _, imp := range file.Imports {
			name, _ := strconv.Unquote(imp.Path.Value)
			first, _, _ := strings.Cut(name, "/")
			if strings.Contains(first, ".") && !strings.HasPrefix(name, pluginPrefix+"/engine/plugin") {
				rel, _ := filepath.Rel(root, path)
				t.Errorf("%s imports %s; the portable plugin engine uses only the standard library", filepath.ToSlash(rel), name)
			}
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
}

// src/cto/sandbox is a package of the src/cto module. It stays on the standard library, so the
// contract has no dependency of its own and other languages can follow it from its fixtures.
func TestSandboxContractUsesOnlyTheStandardLibrary(t *testing.T) {
	root := repoRoot(t)
	dir := filepath.Join(root, "src/cto/sandbox")
	if _, err := os.Stat(filepath.Join(dir, "go.mod")); err == nil {
		t.Error("src/cto/sandbox has a go.mod; the sandbox contract is a package of the src/cto module")
	}
	var err error
	err = filepath.WalkDir(dir, func(path string, entry fs.DirEntry, walkErr error) error {
		if walkErr != nil || entry.IsDir() || filepath.Ext(path) != ".go" {
			return walkErr
		}
		file, err := parser.ParseFile(token.NewFileSet(), path, nil, parser.ImportsOnly)
		if err != nil {
			return err
		}
		for _, imp := range file.Imports {
			name, _ := strconv.Unquote(imp.Path.Value)
			first, _, _ := strings.Cut(name, "/")
			if strings.Contains(first, ".") && name != "github.com/webong/ext/src/cto/sandbox" && !strings.HasPrefix(name, "github.com/webong/ext/src/cto/sandbox/") {
				rel, _ := filepath.Rel(root, path)
				t.Errorf("%s imports %s; src/cto/sandbox uses only the standard library", filepath.ToSlash(rel), name)
			}
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
}

// The plugin engine is layered. transport (how frames travel) and validate (how values are
// checked) are leaves: they import neither host nor guest, and not each other. host (what runs
// plugins on a machine) and guest (what a plugin implementation uses) build on them but never
// import each other: a plugin must not need host code, and a host must not need a plugin's
// authoring helpers.
func TestEngineGroupsKeepTheirLayering(t *testing.T) {
	root := repoRoot(t)
	forbidden := map[string][]string{
		"host":      {"guest"},
		"guest":     {"host"},
		"transport": {"host", "guest", "validate"},
		"validate":  {"host", "guest", "transport"},
	}
	for group, others := range forbidden {
		for _, other := range others {
			banned := pluginPrefix + "/engine/plugin/" + other
			err := filepath.WalkDir(filepath.Join(root, "pkg/ext-go/engine/plugin", group), func(path string, entry fs.DirEntry, walkErr error) error {
				if walkErr != nil || entry.IsDir() || filepath.Ext(path) != ".go" {
					return walkErr
				}
				file, err := parser.ParseFile(token.NewFileSet(), path, nil, parser.ImportsOnly)
				if err != nil {
					return err
				}
				for _, imp := range file.Imports {
					name, _ := strconv.Unquote(imp.Path.Value)
					if name == banned || strings.HasPrefix(name, banned+"/") {
						rel, _ := filepath.Rel(root, path)
						t.Errorf("%s imports %s; engine/plugin/%s must not import engine/plugin/%s", filepath.ToSlash(rel), name, group, other)
					}
				}
				return nil
			})
			if err != nil {
				t.Fatal(err)
			}
		}
	}
}

// The driver selection (cengine/driver) and the generic C tooling stay independent of plugin behavior.
// The native guest and ledger bindings may consume shared contracts; generic loading stays independent.
func TestSwitcherAndCSideKnowNoLibrary(t *testing.T) {
	root := repoRoot(t)
	// The umbrella published a package at pkg/ext-go/core up to v0.12.0, so the core module has no
	// root package: a program that requires both never sees an ambiguous import.
	if matches, _ := filepath.Glob(filepath.Join(root, "pkg/ext-go/core", "*.go")); len(matches) > 0 {
		t.Errorf("pkg/ext-go/core has Go files at its root (%v); the core module has no root package", matches)
	}
	// The plugin contracts belong to the engine module, and the ledger records to the binding
	// that serves them: no guest or runtime backend uses them, so the stdlib-only engine
	// does not carry them.
	for moved, home := range map[string]string{"plugin": "pkg/ext-go/engine/plugin", "ledger": "pkg/ext-go/cengine/ledger"} {
		if _, err := os.Stat(filepath.Join(root, "pkg/ext-go/core", moved)); err == nil {
			t.Errorf("pkg/ext-go/core/%s exists; it lives in %s", moved, home)
		}
	}
	if _, err := os.Stat(filepath.Join(root, "pkg/ext-go/engine/ledger")); err == nil {
		t.Error("pkg/ext-go/engine/ledger exists; the ledger records, observation and supervisor records and ledgertest live in pkg/ext-go/cengine/ledger")
	}
	// Ext's per-user roots are a host convention, beside the engine binding that uses them.
	if _, err := os.Stat(filepath.Join(root, "pkg/ext-go/engine/plugin/host/home")); err == nil {
		t.Error("pkg/ext-go/engine/plugin/host/home exists; it lives in pkg/ext-go/cengine/pledge/home")
	}
	// The package store, its manifest layout and the trust file are the engine's: Go reaches them
	// through cengine/pledge/host/store and cengine/pledge (storelayout, trust), and keeps no
	// pure-Go copy beside them.
	for moved, home := range map[string]string{
		"store":       "the engine-routed pkg/ext-go/cengine/pledge/host/store",
		"trust":       "the engine's trust services and pkg/ext-go/cengine/pledge/trust",
		"storelayout": "pkg/ext-go/cengine/pledge/storelayout",
	} {
		if _, err := os.Stat(filepath.Join(root, "pkg/ext-go/engine/plugin/host", moved)); err == nil {
			t.Errorf("pkg/ext-go/engine/plugin/host/%s exists; it lives in %s", moved, home)
		}
	}
	// The installed-package host, its store and command scope, and the package helpers are
	// cengine/pledge's, over the engine any driver binds; cgoengine keeps only its cgo drivers and
	// the compatibility root.
	for _, moved := range []string{"host", "packages"} {
		if _, err := os.Stat(filepath.Join(root, "pkg/ext-go/cgoengine/pledge", moved)); err == nil {
			t.Errorf("pkg/ext-go/cgoengine/pledge/%s exists; it lives in pkg/ext-go/cengine/pledge/%s", moved, moved)
		}
	}
	// engine has no host session: the Go session and its process launcher are the test harness
	// engine/plugin/plugintest/refhost, which only tests import.
	for gone, home := range map[string]string{
		"pkg/ext-go/engine/plugin/session.go":         "pkg/ext-go/engine/plugin/plugintest/refhost",
		"pkg/ext-go/engine/plugin/reverse_session.go": "pkg/ext-go/engine/plugin/plugintest/refhost",
		"pkg/ext-go/engine/plugin/host/process":       "pkg/ext-go/engine/plugin/plugintest/refhost/process",
	} {
		if _, err := os.Stat(filepath.Join(root, gone)); err == nil {
			t.Errorf("%s exists; it is the test harness %s", gone, home)
		}
	}
	refhost := pluginPrefix + "/engine/plugin/plugintest/refhost"
	err := filepath.WalkDir(root, func(path string, entry fs.DirEntry, walkErr error) error {
		if walkErr != nil {
			return walkErr
		}
		if entry.IsDir() {
			if name := entry.Name(); name == "node_modules" || name == ".git" || name == "testdata" || strings.HasPrefix(name, ".") && path != root {
				return filepath.SkipDir
			}
			return nil
		}
		if filepath.Ext(path) != ".go" || strings.HasSuffix(path, "_test.go") {
			return nil
		}
		file, err := parser.ParseFile(token.NewFileSet(), path, nil, parser.ImportsOnly)
		if err != nil {
			return nil
		}
		rel, _ := filepath.Rel(root, path)
		rel = filepath.ToSlash(rel)
		for _, imp := range file.Imports {
			name, _ := strconv.Unquote(imp.Path.Value)
			if (name == refhost || strings.HasPrefix(name, refhost+"/")) && !strings.Contains(rel, "/plugintest/") && !strings.HasPrefix(rel, "pkg/ext-go/bench/") {
				t.Errorf("%s imports %s; the Go session is a test harness, and hosts use cgoengine/pledge", rel, name)
			}
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	// Driver selection lives where the drivers register, and the package-writer lock is the
	// engine's (cengine/pledge.AcquirePackageWriter): neither comes back to core.
	for moved, home := range map[string]string{"driver": "pkg/ext-go/cengine/driver", "dirlock": "the engine's package_writer (cengine/pledge.AcquirePackageWriter)"} {
		if _, err := os.Stat(filepath.Join(root, "pkg/ext-go/core", moved)); err == nil {
			t.Errorf("pkg/ext-go/core/%s exists; it lives in %s", moved, home)
		}
	}
	for dir, own := range map[string]string{"pkg/ext-go/cengine": pluginPrefix + "/cengine/"} {
		err := filepath.WalkDir(filepath.Join(root, dir), func(path string, entry fs.DirEntry, walkErr error) error {
			if walkErr == nil && entry.IsDir() && (path == filepath.Join(root, "pkg/ext-go/cengine/cguest/backend") || path == filepath.Join(root, "pkg/ext-go/cengine/cguest/guest") || path == filepath.Join(root, "pkg/ext-go/cengine/ledger") || path == filepath.Join(root, "pkg/ext-go/cengine/pledge")) {
				return filepath.SkipDir
			}
			if walkErr != nil || entry.IsDir() || filepath.Ext(path) != ".go" {
				return walkErr
			}
			file, err := parser.ParseFile(token.NewFileSet(), path, nil, parser.ImportsOnly)
			if err != nil {
				return err
			}
			for _, imp := range file.Imports {
				name, _ := strconv.Unquote(imp.Path.Value)
				if strings.HasPrefix(name, "github.com/webong/ext/") && (!strings.HasPrefix(name, own) || strings.HasPrefix(name, pluginPrefix+"/cengine/cguest/backend") || strings.HasPrefix(name, pluginPrefix+"/cengine/cguest/guest")) {
					rel, _ := filepath.Rel(root, path)
					t.Errorf("%s imports %s; the switcher and the C side know no library", filepath.ToSlash(rel), name)
				}
			}
			return nil
		})
		if err != nil {
			t.Fatal(err)
		}
	}
}

// Core cannot import either engine, and the Go engine cannot reach the
// native binding. Cengine may build on core and engine.
func TestEngineLayersHaveNoBackEdges(t *testing.T) {
	root := repoRoot(t)
	for _, layer := range []string{"core", "engine", "cengine"} {
		base := filepath.Join(root, "pkg/ext-go", layer)
		err := filepath.WalkDir(base, func(path string, entry fs.DirEntry, walkErr error) error {
			if walkErr != nil {
				return walkErr
			}
			if entry.IsDir() {
				if path != base {
					if _, err := os.Stat(filepath.Join(path, "go.mod")); err == nil {
						return filepath.SkipDir
					}
				}
				return nil
			}
			if filepath.Ext(path) != ".go" {
				return nil
			}
			f, err := parser.ParseFile(token.NewFileSet(), path, nil, parser.ImportsOnly)
			if err != nil {
				return err
			}
			for _, imp := range f.Imports {
				name, _ := strconv.Unquote(imp.Path.Value)
				if strings.HasPrefix(name, "github.com/webong/ext/src/ctx/system") {
					t.Errorf("%s imports OS substrate %s; SDK bindings use ledger wire records", path, name)
				}
				forbidden := []string{}
				if layer != "cengine" {
					forbidden = []string{"cengine", "cgoengine", "c2goengine"}
				}
				if layer == "core" {
					forbidden = append(forbidden, "engine")
				}
				for _, target := range forbidden {
					prefix := pluginPrefix + "/" + target
					if name == prefix || strings.HasPrefix(name, prefix+"/") {
						t.Errorf("%s imports %s against core -> engine -> cengine layering", path, name)
					}
				}
			}
			return nil
		})
		if err != nil {
			t.Fatal(err)
		}
	}
}
