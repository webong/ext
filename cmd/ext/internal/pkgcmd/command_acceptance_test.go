package pkgcmd

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/plugin/host"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/store"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/storelayout"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
)

var commandTestRef = plugin.ContractRef{Name: "command.test", Version: "v1"}

func commandTestDescriptor(id string) plugin.Descriptor {
	d := plugin.Descriptor{APIVersion: plugin.APIVersion, Identity: plugin.Identity{ID: id, Revision: "test", Version: "1.0.0"}, Contracts: []plugin.Contract{RunContract}}
	service := plugin.Contract{ContractRef: commandTestRef, Operations: []plugin.Operation{{Name: "echo"}}}
	if id == "test/provider" {
		d.Contracts = append(d.Contracts, service)
	} else {
		d.Reverse = []plugin.Contract{service}
	}
	return d
}

// Invoked by TestMain only inside the sealed fixture guest.
func commandAcceptanceGuest() int {
	id := os.Getenv("EXT_COMMAND_ID")
	d := commandTestDescriptor(id)
	executable, _ := os.Executable()
	if root := os.Getenv("EXT_TEST_COMMAND_RECORD"); root != "" {
		data, _ := json.Marshal(map[string]any{"pid": os.Getpid(), "executable": executable})
		if err := os.WriteFile(filepath.Join(root, strings.ReplaceAll(id, "/", "-")+".json"), data, 0600); err != nil {
			return 2
		}
	}
	guest, err := jsonline.NewFuncGuest(d, func(ctx context.Context, method string, payload json.RawMessage) (any, error) {
		if method == "command.test.echo" {
			return map[string]string{"value": "provider", "executable": executable}, nil
		}
		var r request
		if err := json.Unmarshal(payload, &r); err != nil {
			return nil, err
		}
		mode := ""
		if len(r.Args) > 0 {
			mode = r.Args[0]
		}
		switch mode {
		case "cat":
			_, err := io.Copy(os.Stdout, os.Stdin)
			return response{}, err
		case "nested":
			caller := plugin.ReverseFrom(ctx)
			if caller == nil {
				return nil, fmt.Errorf("no reverse caller")
			}
			result, err := caller.Call(ctx, commandTestRef, "echo", json.RawMessage(`{}`))
			if err != nil {
				return nil, err
			}
			fmt.Fprintln(os.Stdout, string(result))
		case "wait":
			fmt.Fprintln(os.Stdout, "ready")
			select {}
		case "exit":
			return response{Exit: 7}, nil
		case "flood":
			for {
				if _, err := os.Stdout.Write(bytes.Repeat([]byte("x"), 8192)); err != nil {
					return nil, err
				}
			}
		case "fd":
			if len(r.Args) != 3 {
				return nil, fmt.Errorf("missing fd flag")
			}
			var fd int
			fmt.Sscan(r.Args[2], &fd)
			file := os.NewFile(uintptr(fd), "input")
			if file == nil {
				return nil, fmt.Errorf("invalid fd")
			}
			defer file.Close()
			_, err := io.Copy(os.Stdout, file)
			return response{}, err
		default:
			return nil, fmt.Errorf("unknown mode %s", mode)
		}
		return response{}, nil
	}, jsonline.FuncOptions{})
	if err != nil {
		return 3
	}
	if os.Getenv("EXT_TEST_COMMAND_BAD_AUTH") == "1" {
		wrong, e := net.Dial("tcp", os.Getenv("EXT_COMMAND_ADDR"))
		if e != nil {
			return 10
		}
		wrong.SetDeadline(time.Now().Add(2 * time.Second))
		io.WriteString(wrong, strings.Repeat("0", 64)+"\n")
		b := make([]byte, 1)
		n, _ := wrong.Read(b)
		wrong.Close()
		if n != 0 {
			return 11
		}
	}
	conn, err := net.Dial("tcp", os.Getenv("EXT_COMMAND_ADDR"))
	if err != nil {
		return 4
	}
	if _, err = io.WriteString(conn, os.Getenv("EXT_COMMAND_TOKEN")+"\n"); err != nil {
		return 5
	}
	if err = jsonline.ServeGuest(context.Background(), conn, guest); err != nil {
		return 6
	}
	return 0
}

// This runs the real CLI, installed sealed packages, and native runtime. It is
// opt-in locally and required by the package acceptance gate.
func TestCommandGraphCLI(t *testing.T) {
	cli := os.Getenv("EXT_COMMAND_TEST_CLI")
	if cli == "" {
		t.Skip("requires EXT_COMMAND_TEST_CLI")
	}
	if os.Getenv("EXT_PLUGIN_LIBRARY") == "" {
		t.Fatal("requires native plugin library")
	}
	home := t.TempDir()
	records := t.TempDir()
	temporary := t.TempDir()
	t.Setenv("EXT_HOME", home)
	t.Setenv("EXT_TEST_COMMAND_RECORD", records)
	t.Setenv("TMPDIR", temporary)
	t.Setenv("TMP", temporary)
	t.Setenv("TEMP", temporary)
	run := func(args ...string) []byte {
		t.Helper()
		c := exec.Command(cli, args...)
		out, err := c.CombinedOutput()
		if err != nil {
			t.Fatalf("ext %v: %v\n%s", args, err, out)
		}
		return out
	}
	for _, id := range []string{"test/provider", "test/consumer"} {
		dir := t.TempDir()
		name := "guest"
		if runtime.GOOS == "windows" {
			name += ".exe"
		}
		body, err := os.ReadFile(os.Args[0])
		if err != nil {
			t.Fatal(err)
		}
		path := filepath.Join(dir, name)
		if err = os.WriteFile(path, body, 0700); err != nil {
			t.Fatal(err)
		}
		d := commandTestDescriptor(id)
		m, err := packagekit.ExecutableManifest(id, "1.0.0", d.Contracts, path)
		if err != nil {
			t.Fatal(err)
		}
		m.Descriptor = d
		if id == "test/consumer" {
			m.Requires = []packagekit.Dependency{{Contract: commandTestRef, Operation: "echo"}}
		}
		m.Metadata = map[string]json.RawMessage{MetadataKey: json.RawMessage(`{"commands":[{"name":"consumer","transport":"socket","fdFlags":["--input-fd"]}]}`)}
		if id == "test/provider" {
			m.Metadata[MetadataKey] = json.RawMessage(`{"commands":[{"name":"provider","transport":"socket"}]}`)
		}
		if err = store.WriteManifest(dir, m); err != nil {
			t.Fatal(err)
		}
		run("package", "install", dir)
		run("package", "trust", id)
	}
	checkCleanup := func() {
		t.Helper()
		entries, err := os.ReadDir(temporary)
		if err != nil {
			t.Fatal(err)
		}
		for _, e := range entries {
			if strings.HasPrefix(e.Name(), "ext-graph-snapshot-") {
				t.Errorf("snapshot leaked: %s", e.Name())
			}
		}
		if runtime.GOOS != "windows" {
			files, e := os.ReadDir(records)
			if e != nil {
				t.Fatal(e)
			}
			for _, file := range files {
				data, e := os.ReadFile(filepath.Join(records, file.Name()))
				if e != nil {
					t.Fatal(e)
				}
				var record struct{ PID int }
				if e = json.Unmarshal(data, &record); e != nil {
					t.Fatal(e)
				}
				process, e := os.FindProcess(record.PID)
				if e != nil {
					continue
				}
				if e = process.Signal(syscall.Signal(0)); e == nil {
					t.Errorf("guest process %d survived CLI shutdown", record.PID)
				}
				process.Release()
			}
		}
	}
	t.Run("binary-pipeline", func(t *testing.T) {
		input := bytes.Repeat([]byte{'a', 0, 255, '\n'}, 65536)
		cmd := exec.Command(cli, "consumer", "cat")
		cmd.Stdin = bytes.NewReader(input)
		var errout bytes.Buffer
		cmd.Stderr = &errout
		out, err := cmd.Output()
		if err != nil || !bytes.Equal(input, out) {
			t.Fatalf("pipeline: %v stderr %s bytes %d/%d", err, errout.String(), len(out), len(input))
		}
		checkCleanup()
	})
	t.Run("inherited-fd", func(t *testing.T) {
		if runtime.GOOS == "windows" {
			t.Skip("numeric inherited descriptors are POSIX")
		}
		f, err := os.CreateTemp(t.TempDir(), "fd")
		if err != nil {
			t.Fatal(err)
		}
		defer f.Close()
		f.WriteString("explicit descriptor")
		f.Seek(0, 0)
		cmd := exec.Command(cli, "consumer", "fd", "--input-fd", "3")
		cmd.ExtraFiles = []*os.File{f}
		out, err := cmd.CombinedOutput()
		if err != nil || string(out) != "explicit descriptor" {
			t.Fatalf("descriptor: %v %q", err, out)
		}
		checkCleanup()
	})
	t.Run("nested", func(t *testing.T) {
		out := run("consumer", "nested")
		var result struct{ Value, Executable string }
		if err := json.Unmarshal(out, &result); err != nil || result.Value != "provider" {
			t.Fatalf("nested: %s %v", out, err)
		}
		if !strings.Contains(result.Executable, "ext-graph-snapshot-") {
			t.Fatalf("provider not isolated: %s", result.Executable)
		}
		if _, err := os.Stat(result.Executable); !os.IsNotExist(err) {
			t.Fatalf("provider copy survived: %v", err)
		}
		checkCleanup()
	})
	t.Run("authentication", func(t *testing.T) {
		t.Setenv("EXT_TEST_COMMAND_BAD_AUTH", "1")
		out := run("consumer", "nested")
		if !bytes.Contains(out, []byte("provider")) {
			t.Fatalf("authenticated call failed: %s", out)
		}
		checkCleanup()
	})
	t.Run("exit-code", func(t *testing.T) {
		cmd := exec.Command(cli, "consumer", "exit")
		err := cmd.Run()
		if e, ok := err.(*exec.ExitError); !ok || e.ExitCode() != 7 {
			t.Fatalf("exit: %v", err)
		}
		checkCleanup()
	})
	t.Run("closed-pipeline", func(t *testing.T) {
		if runtime.GOOS == "windows" {
			t.Skip("POSIX SIGPIPE")
		}
		r, w, err := os.Pipe()
		if err != nil {
			t.Fatal(err)
		}
		r.Close()
		defer w.Close()
		cmd := exec.Command(cli, "consumer", "flood")
		cmd.Stdout = w
		var diagnostics bytes.Buffer
		cmd.Stderr = &diagnostics
		err = cmd.Run()
		if e, ok := err.(*exec.ExitError); !ok || e.ExitCode() != 141 || diagnostics.Len() != 0 {
			t.Fatalf("closed pipe: %v %s", err, diagnostics.String())
		}
		checkCleanup()
	})
	t.Run("cancellation", func(t *testing.T) {
		if runtime.GOOS == "windows" {
			t.Skip("os.Interrupt delivery is POSIX; Windows deadline test covers native cleanup")
		}
		cmd := exec.Command(cli, "consumer", "wait")
		out, err := cmd.StdoutPipe()
		if err != nil {
			t.Fatal(err)
		}
		var diagnostics bytes.Buffer
		cmd.Stderr = &diagnostics
		if err = cmd.Start(); err != nil {
			t.Fatal(err)
		}
		defer func() {
			if cmd.ProcessState == nil {
				cmd.Process.Kill()
				cmd.Wait()
			}
		}()
		ready := make(chan error, 1)
		go func() {
			b := make([]byte, 6)
			_, e := io.ReadFull(out, b)
			if e == nil && string(b) != "ready\n" {
				e = fmt.Errorf("bad ready %q", b)
			}
			ready <- e
		}()
		select {
		case e := <-ready:
			if e != nil {
				t.Fatal(e)
			}
		case <-time.After(15 * time.Second):
			t.Fatal("guest did not start")
		}
		if err = cmd.Process.Signal(os.Interrupt); err != nil {
			t.Fatal(err)
		}
		done := make(chan error, 1)
		go func() { done <- cmd.Wait() }()
		select {
		case <-done:
		case <-time.After(5 * time.Second):
			t.Fatal("cancellation did not join graph")
		}
		checkCleanup()
	})
	t.Run("deadline", func(t *testing.T) {
		s, err := store.NewWithLayout(filepath.Join(home, "packages"), store.Limits{}, storelayout.Ext())
		if err != nil {
			t.Fatal(err)
		}
		installed, err := s.Load("test/consumer")
		if err != nil {
			t.Fatal(err)
		}
		trust, err := LoadTrust(home)
		if err != nil {
			t.Fatal(err)
		}
		var output, diagnostics bytes.Buffer
		code := runCommandGraph(installed, Declared{Name: "consumer", Transport: "socket"}, host.Options{Timeout: 100 * time.Millisecond}, s, trust, []string{"wait"}, &output, &diagnostics)
		if code == 0 || !strings.Contains(diagnostics.String(), "timeout") {
			t.Fatalf("deadline: %d %q", code, diagnostics.String())
		}
		checkCleanup()
	})
	t.Run("revoked-provider", func(t *testing.T) {
		run("package", "untrust", "test/provider")
		cmd := exec.Command(cli, "consumer", "nested")
		if err := cmd.Run(); err == nil {
			t.Fatal("untrusted provider launched")
		}
		checkCleanup()
	})
}
