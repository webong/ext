package pledge

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

// installed lays out one package of the store by hand: a script as its argv entrypoint.
func installed(t *testing.T, root, id, protocol, script string) {
	t.Helper()
	dir := filepath.Join(root, strings.ReplaceAll(id, "/", "%2f"))
	if err := os.MkdirAll(filepath.Join(dir, "bin"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, "bin", "run"), []byte(script), 0o755); err != nil {
		t.Fatal(err)
	}
	sum := sha256.Sum256([]byte(script))
	manifest := fmt.Sprintf(`{"apiVersion":"ext.io/v1","kind":"package","identity":{"id":%q,"revision":"1"},`+
		`"contracts":[{"name":"example","version":"v1","operations":[{"name":"run"}]}],`+
		`"artifacts":[{"name":"run","path":"bin/run","sha256":%q}],`+
		`"entrypoints":[{"name":"main","runtime":"argv","artifact":"run","protocols":[%q]}]}`, id, hex.EncodeToString(sum[:]), protocol)
	if err := os.WriteFile(filepath.Join(dir, "plugin.json"), []byte(manifest), 0o644); err != nil {
		t.Fatal(err)
	}
}

func TestRunPackage(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("scripts are POSIX shell")
	}
	lib, err := Default()
	if err != nil {
		t.Skipf("no native library: %v", err)
	}
	base := t.TempDir()
	packages, home, temp := filepath.Join(base, "packages"), filepath.Join(base, "home"), filepath.Join(base, "temp")
	for _, dir := range []string{packages, home, temp} {
		if err := os.MkdirAll(dir, 0o755); err != nil {
			t.Fatal(err)
		}
	}
	installed(t, packages, "example/ok", "example/1", "#!/bin/sh\nprintf '{\"say\":\"%s %s\"}' \"$1\" \"$FOO\"\necho warn >&2\n")
	installed(t, packages, "example/fail", "example/1", "#!/bin/sh\necho partial\nexit 3\n")
	installed(t, packages, "example/adapter", "ext.adapter/2.0",
		"#!/bin/sh\nfor a in \"$@\"; do printf '%s|' \"$a\"; done\nprintf '%s %s %s %s' \"$EXT_ADAPTER_NAME\" \"$EXT_PROJECT_DIR\" \"$EXT_ADAPTER_VALUE_SPACE\" \"$EXT_PROFILE\"\n")
	trust := filepath.Join(home, ".package-trust.json")
	options := func(id string) RunOptions {
		return RunOptions{PackagesRoot: packages, Home: home, ID: id, Trust: &RunTrust{Path: trust, Scope: "example/v1"},
			Contract: "example", Version: "v1", Protocol: "example/1", Operation: "inventory",
			Environment: []string{"FOO=bar", "PATH=/usr/bin:/bin"}, TempRoot: temp, Timeout: 10 * time.Second, MaxStdout: 4096, MaxStderr: 256}
	}
	code := func(err error) string {
		var c *library.CodeError
		if errors.As(err, &c) {
			return c.Name
		}
		return fmt.Sprint(err)
	}
	if _, err := lib.RunPackage(options("example/ok")); code(err) != "denied" {
		t.Fatalf("an unapproved package ran: %v", err)
	}
	for _, id := range []string{"example/ok", "example/fail", "example/adapter"} {
		var digest string
		if err := lib.Objects().Library().Call("store_digest", map[string]any{"root": packages, "id": id}, &digest); err != nil {
			t.Fatal(err)
		}
		if err := lib.Objects().Library().Call("trust_record", map[string]any{"path": trust, "scope": "example/v1", "id": id, "digest": digest}, nil); err != nil {
			t.Fatal(err)
		}
	}
	got, err := lib.RunPackage(options("example/ok"))
	if err != nil || got.State != RunOK || got.Exit != 0 || got.Stdout != `{"say":"inventory bar"}` || got.Stderr != "warn\n" {
		t.Fatalf("%+v %v", got, err)
	}
	got, err = lib.RunPackage(options("example/fail"))
	if err != nil || got.State != RunFailed || got.Exit != 3 || got.Stdout != "partial\n" {
		t.Fatalf("%+v %v", got, err)
	}
	selection := "work"
	adapter := options("example/adapter")
	adapter.Protocol, adapter.Operation = "ext.adapter/2.0", "share"
	adapter.Environment = append(adapter.Environment, "EXT_PROFILE=stale")
	adapter.Adapter = &AdapterRequest{Selection: &selection, Arguments: []string{"a b"},
		Values: map[string]string{"space": "s"}, Project: "/p"}
	got, err = lib.RunPackage(adapter)
	if err != nil || got.State != RunOK || got.Stdout != "share|work|--|a b|example/adapter /p s " {
		t.Fatalf("%+v %v", got, err)
	}
	command, err := lib.AdapterCommand(AdapterCall{Executable: "/a/run", ID: "example/adapter", Version: "2.0",
		Operation: "doctor", Environment: []string{"K=1"}, Adapter: AdapterRequest{Selection: &selection, Profile: "p"}})
	if err != nil || command.Program != "/a/run" || strings.Join(command.Arguments, " ") != "/a/run doctor work" ||
		strings.Join(command.Environment, " ") != "K=1 EXT_ADAPTER_API=2.0 EXT_ADAPTER_NAME=example/adapter "+
			"EXT_ADAPTER_COMMAND=example/adapter EXT_ADAPTER_REAL_COMMAND= EXT_PROJECT_DIR= EXT_PROFILE=p" {
		t.Fatalf("%+v %v", command, err)
	}
	if left, _ := os.ReadDir(temp); len(left) != 0 {
		t.Fatalf("private copies left: %v", left)
	}
}
