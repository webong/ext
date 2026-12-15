package plugin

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
func installed(t *testing.T, root, id, script string) {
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
		`"entrypoints":[{"name":"main","runtime":"argv","artifact":"run","protocols":["example/1"]}]}`, id, hex.EncodeToString(sum[:]))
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
	installed(t, packages, "example/ok", "#!/bin/sh\nprintf '{\"say\":\"%s %s\"}' \"$1\" \"$FOO\"\necho warn >&2\n")
	installed(t, packages, "example/fail", "#!/bin/sh\necho partial\nexit 3\n")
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
	for _, id := range []string{"example/ok", "example/fail"} {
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
	if left, _ := os.ReadDir(temp); len(left) != 0 {
		t.Fatalf("private copies left: %v", left)
	}
}
