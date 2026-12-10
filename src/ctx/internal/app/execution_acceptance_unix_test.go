//go:build darwin || linux || freebsd

package app

import (
	"bytes"
	"errors"
	"fmt"
	adapter "github.com/webong/ext/pkg/ext-go/engine/plugin/host/adapter"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
)

// Runs the real Go CLI and installed CTX product, not an in-process substitute.
func TestAdapterExecutionCLI(t *testing.T) {
	cli, product := os.Getenv("EXT_COMMAND_TEST_CLI"), os.Getenv("EXT_CTX_TEST_PACKAGE")
	if cli == "" || product == "" {
		t.Skip("requires staged Go CLI and CTX package")
	}
	root := t.TempDir()
	home := filepath.Join(root, "home")
	records := filepath.Join(root, "records")
	temporary := filepath.Join(root, "tmp")
	for _, p := range []string{records, temporary} {
		if e := os.MkdirAll(p, 0700); e != nil {
			t.Fatal(e)
		}
	}
	t.Setenv("EXT_HOME", home)
	t.Setenv("EXT_ADAPTER_HOME", filepath.Join(home, "adapters"))
	t.Setenv("EXT_TEST_PROCESS_RECORD", records)
	t.Setenv("TMPDIR", temporary)
	t.Setenv("EXT_LEDGER_PATH", filepath.Join(root, "ledger"))
	run := func(args ...string) []byte {
		t.Helper()
		c := exec.Command(cli, args...)
		b, e := c.CombinedOutput()
		if e != nil {
			t.Fatalf("%v: %v %s", args, e, b)
		}
		return b
	}
	run("package", "install", product)
	run("package", "trust", "ext/ctx")
	store := adapter.NewStore(adapter.Home())
	for _, name := range []string{"vault", "caller"} {
		source := filepath.Join(root, name)
		if e := os.MkdirAll(source, 0700); e != nil {
			t.Fatal(e)
		}
		manifest := fmt.Sprintf("api_version = \"2.0\"\nname = %q\nruntime = \"computer\"\nsurfaces = \"shell\"\nexecutable = \"guest\"\ncapabilities = \"validate,doctor,share\"\nshare_spaces = \"credential\"\nselectable = \"false\"\nself_contained = \"true\"\n", name)
		if name == "caller" {
			manifest += "dependencies_darwin = \"credential:vault@2.0\"\ndependencies_linux = \"credential:vault@2.0\"\n"
		}
		if e := adapter.WriteKeyValueManifest(source, manifest); e != nil {
			t.Fatal(e)
		}
		script := `#!/bin/sh
set -eu
if [ "$1" = doctor ]; then printf diagnostic; exit 0; fi
printf '%s\n%s\n' "$$" "$0" > "$EXT_TEST_PROCESS_RECORD/$EXT_ADAPTER_NAME"
case "$6" in
 binary) cat "$EXT_TEST_PROCESS_RECORD/data" ;;
 nested) "$EXT_EXECUTABLE" ctx credential get vault:binary --stdout ;;
 fail) exit 17 ;;
 wait) sleep 60 & child=$!; echo "$child" > "$EXT_TEST_PROCESS_RECORD/child"; wait "$child" ;;
 *) exit 2 ;;
esac
`
		if e := os.WriteFile(filepath.Join(source, "guest"), []byte(script), 0700); e != nil {
			t.Fatal(e)
		}
		installed, e := store.Install(source)
		if e != nil {
			t.Fatal(e)
		}
		if e = store.Trust(installed); e != nil {
			t.Fatal(e)
		}
	}
	payload := bytes.Repeat([]byte{0, 255, 1, 10}, 32768)
	if e := os.WriteFile(filepath.Join(records, "data"), payload, 0600); e != nil {
		t.Fatal(e)
	}
	clean := func() {
		t.Helper()
		entries, e := os.ReadDir(temporary)
		if e != nil {
			t.Fatal(e)
		}
		for _, v := range entries {
			if strings.HasPrefix(v.Name(), "ext-command-graph-") || strings.HasPrefix(v.Name(), "ext-graph-snapshot-") {
				t.Errorf("snapshot leaked: %s", v.Name())
			}
		}
	}
	get := func(key string) *exec.Cmd {
		c := exec.Command(cli, "ctx", "credential", "get", key, "--stdout")
		c.Stdout = io.Discard
		return c
	}
	for _, mode := range []string{"binary", "nested"} {
		t.Run(mode, func(t *testing.T) {
			c := get("caller:" + mode)
			var out, stderr bytes.Buffer
			c.Stdout, c.Stderr = &out, &stderr
			if e := c.Run(); e != nil {
				t.Fatalf("%v: %s", e, stderr.String())
			}
			if !bytes.Equal(payload, out.Bytes()) {
				t.Fatalf("binary output: %d bytes", out.Len())
			}
			clean()
		})
	}
	t.Run("exit", func(t *testing.T) {
		var exit *exec.ExitError
		if e := get("caller:fail").Run(); !errors.As(e, &exit) || exit.ExitCode() != 17 {
			t.Fatalf("adapter exit: %v", e)
		}
		clean()
	})
	t.Run("cancellation", func(t *testing.T) {
		c := get("caller:wait")
		var stderr bytes.Buffer
		c.Stderr = &stderr
		if e := c.Start(); e != nil {
			t.Fatal(e)
		}
		defer func() {
			if c.ProcessState == nil {
				c.Process.Kill()
				c.Wait()
			}
		}()
		deadline := time.Now().Add(5 * time.Second)
		var child int
		for time.Now().Before(deadline) {
			b, e := os.ReadFile(filepath.Join(records, "child"))
			if e == nil {
				child, _ = strconv.Atoi(strings.TrimSpace(string(b)))
				if child > 0 {
					break
				}
			}
			time.Sleep(10 * time.Millisecond)
		}
		if child == 0 {
			t.Fatalf("adapter did not start: %s", stderr.String())
		}
		c.Process.Signal(os.Interrupt)
		done := make(chan error, 1)
		go func() { done <- c.Wait() }()
		select {
		case <-done:
		case <-time.After(5 * time.Second):
			t.Fatal("CLI did not cancel")
		}
		deadline = time.Now().Add(3 * time.Second)
		for time.Now().Before(deadline) {
			if syscall.Kill(child, 0) == syscall.ESRCH {
				break
			}
			time.Sleep(10 * time.Millisecond)
		}
		if syscall.Kill(child, 0) == nil {
			syscall.Kill(child, syscall.SIGKILL)
			t.Fatal("adapter descendant survived cancellation")
		}
		clean()
	})
	t.Run("diagnostic", func(t *testing.T) {
		output := run("ctx", "adapter", "test", filepath.Join(root, "caller"))
		if !bytes.Contains(output, []byte("diagnostic")) {
			t.Fatalf("diagnostic: %q", output)
		}
		clean()
	})
	t.Run("revoked-provider", func(t *testing.T) {
		if e := store.RemoveTrust("vault"); e != nil {
			t.Fatal(e)
		}
		c := get("caller:nested")
		if e := c.Run(); e == nil {
			t.Fatal("revoked provider launched")
		}
		clean()
	})
}
