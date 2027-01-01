package admission

import (
	"context"
	"encoding/json"
	"fmt"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/packages"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge/host/store"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
	"github.com/webong/ext/src/cto/internal/sandboxadmission"
	"github.com/webong/ext/src/cto/sandbox"
)

var commandContract = pledge.Contract{ContractRef: pledge.ContractRef{Name: "ext.command", Version: "v1"}, Operations: []pledge.Operation{{Name: "run", Progress: true}}}
var admissionContract = pledge.Contract{ContractRef: pledge.ContractRef{Name: "ext.sandbox.admission", Version: "v1"}, Operations: []pledge.Operation{{Name: "run"}}}

func cliFixture() int {
	d := pledge.Descriptor{APIVersion: pledge.APIVersion, Identity: pledge.Identity{ID: os.Getenv("EXT_COMMAND_ID"), Revision: os.Getenv("EXT_COMMAND_REVISION"), Version: os.Getenv("EXT_COMMAND_VERSION")}, Contracts: []pledge.Contract{commandContract}, Reverse: []pledge.Contract{admissionContract}}
	guest, err := jsonline.NewFuncGuest(d, func(ctx context.Context, _ string, body json.RawMessage) (any, error) {
		var r struct{ Args []string }
		if err := json.Unmarshal(body, &r); err != nil {
			return nil, err
		}
		if len(r.Args) != 1 {
			return nil, fmt.Errorf("one admission request required")
		}
		output, err := pledge.ReverseFrom(ctx).Call(ctx, admissionContract.ContractRef, "run", json.RawMessage(r.Args[0]))
		if err != nil {
			return nil, err
		}
		fmt.Fprintln(os.Stdout, string(output))
		return map[string]int{"exit": 0}, nil
	}, jsonline.FuncOptions{})
	if err != nil {
		return 90
	}
	conn, err := net.Dial("tcp", os.Getenv("EXT_COMMAND_ADDR"))
	if err != nil {
		return 91
	}
	defer conn.Close()
	if _, err = fmt.Fprintln(conn, os.Getenv("EXT_COMMAND_TOKEN")); err != nil {
		return 92
	}
	if err = jsonline.ServeGuest(context.Background(), conn, guest); err != nil {
		return 93
	}
	return 0
}

// Real installed CTO and a consumer command exercise reverse-call admission
// through the public CLI, outside the repository. The test binary is the runner.
func TestAdmissionCLI(t *testing.T) {
	cli, cto := os.Getenv("EXT_CTO_TEST_CLI"), os.Getenv("EXT_CTO_TEST_GUEST")
	if cli == "" || cto == "" {
		t.Skip("requires package acceptance CLI and CTO guest")
	}
	home, outside := t.TempDir(), t.TempDir()
	env := append(os.Environ(), "EXT_HOME="+home)
	command := func(args ...string) *exec.Cmd { c := exec.Command(cli, args...); c.Dir, c.Env = outside, env; return c }
	program := func(args ...string) *exec.Cmd { c := exec.Command(cto, args...); c.Dir, c.Env = outside, env; return c }
	run := func(args ...string) {
		t.Helper()
		if out, err := command(args...).CombinedOutput(); err != nil {
			t.Fatalf("%v: %v\n%s", args, err, out)
		}
	}
	for _, id := range []string{"test/cto", "test/admission"} {
		dir := t.TempDir()
		path := filepath.Join(dir, "guest")
		if runtime.GOOS == "windows" {
			path += ".exe"
		}
		binary := cto
		if id == "test/admission" {
			binary = os.Args[0]
		}
		data, err := os.ReadFile(binary)
		if err != nil {
			t.Fatal(err)
		}
		if err = os.WriteFile(path, data, 0700); err != nil {
			t.Fatal(err)
		}
		// CTO is no command: it serves admission from an entrypoint that takes the command
		// socket. The consumer is an ordinary addon command that requires admission.
		contracts := []pledge.Contract{admissionContract}
		if id == "test/admission" {
			contracts = []pledge.Contract{commandContract}
		}
		m, err := packages.ExecutableManifest(id, "1.0.0", contracts, path)
		if err != nil {
			t.Fatal(err)
		}
		if id == "test/cto" {
			for i := range m.Entrypoints {
				m.Entrypoints[i].Transport = packagekit.TransportSocket
			}
		} else {
			m.Descriptor.Reverse = []pledge.Contract{admissionContract}
			m.Requires = []packagekit.Dependency{{Contract: admissionContract.ContractRef, Operation: "run", Provider: "test/cto"}}
			m.Metadata = map[string]json.RawMessage{"ext.command/v1": json.RawMessage(`{"commands":[{"name":"admission-fixture","transport":"socket"}]}`)}
		}
		if err = store.WriteManifest(dir, m); err != nil {
			t.Fatal(err)
		}
		run("package", "install", dir)
		run("package", "trust", id)
	}
	for _, mode := range []string{"ok-child", "process-child", "slow-child", "fail", "silent"} {
		t.Run(mode, func(t *testing.T) {
			heartbeat := filepath.Join(t.TempDir(), "heartbeat")
			r := request(t, mode)
			r.TimeoutMs = 2000
			r.Env = append(r.Env, "CTO_HEARTBEAT="+heartbeat, "CTO_EXECUTED="+heartbeat+".executed")
			body, err := json.Marshal(sandboxadmission.NewRequest("run", "test-"+mode, r))
			if err != nil {
				t.Fatal(err)
			}
			out, err := command("admission-fixture", string(body)).CombinedOutput()
			if mode == "process-child" || mode == "silent" {
				if err == nil {
					t.Fatalf("expected refusal: %s", out)
				}
				want := "denied"
				if mode == "silent" {
					want = "timeout"
				}
				if !strings.Contains(string(out), want) {
					t.Fatalf("wrong refusal: %s", out)
				}
				if _, e := os.Stat(heartbeat + ".executed"); !os.IsNotExist(e) {
					t.Fatalf("guest ran before approval: %v", e)
				}
			} else {
				if err != nil {
					t.Fatalf("%v: %s", err, out)
				}
				var response sandboxadmission.ResponseEnvelope[sandbox.AdmissionResult]
				if err = json.Unmarshal(out, &response); err != nil {
					t.Fatalf("%v: %s", err, out)
				}
				result, err := response.Open("run")
				if err != nil {
					t.Fatalf("%v: %s", err, out)
				}
				want := 0
				if mode == "fail" {
					want = 7
				}
				if mode == "slow-child" {
					want = -1
				}
				if result.ExitCode != want || result.TimedOut != (mode == "slow-child") {
					t.Fatalf("%+v", result)
				}
			}
			if mode == "ok-child" || mode == "process-child" || mode == "slow-child" {
				assertHeartbeatStopped(t, heartbeat)
			}
		})
	}
	if runtime.GOOS != "windows" {
		t.Run("cancellation", func(t *testing.T) {
			heartbeat := filepath.Join(t.TempDir(), "heartbeat")
			r := request(t, "slow-child")
			r.Env = append(r.Env, "CTO_HEARTBEAT="+heartbeat, "CTO_EXECUTED="+heartbeat+".executed")
			body, _ := json.Marshal(sandboxadmission.NewRequest("run", "test-cancel", r))
			c := command("admission-fixture", string(body))
			if err := c.Start(); err != nil {
				t.Fatal(err)
			}
			done := make(chan error, 1)
			go func() { done <- c.Wait() }()
			defer c.Process.Kill()
			deadline := time.Now().Add(10 * time.Second)
			for {
				if _, err := os.Stat(heartbeat + ".executed"); err == nil {
					break
				}
				if time.Now().After(deadline) {
					t.Fatal("runner never executed")
				}
				time.Sleep(10 * time.Millisecond)
			}
			if err := c.Process.Signal(os.Interrupt); err != nil {
				t.Fatal(err)
			}
			select {
			case <-done:
			case <-time.After(5 * time.Second):
				t.Fatal("CLI did not cancel")
			}
			// Native parent-death supervision is asynchronous when the owning guest is stopped.
			time.Sleep(100 * time.Millisecond)
			assertHeartbeatStopped(t, heartbeat)
		})
		t.Run("wrapper-fd", func(t *testing.T) {
			rd, wr, err := os.Pipe()
			if err != nil {
				t.Fatal(err)
			}
			defer rd.Close()
			if _, err = wr.WriteString("not-json"); err != nil {
				t.Fatal(err)
			}
			wr.Close()
			// cto is a program, not an ext command: its launch descriptor reaches it directly.
			c := program("exec", "--launch-fd", "3")
			c.ExtraFiles = []*os.File{rd}
			out, err := c.CombinedOutput()
			if exit, ok := err.(*exec.ExitError); !ok || exit.ExitCode() != 2 || !strings.Contains(string(out), "not valid JSON") {
				t.Fatalf("descriptor forwarding: %v: %s", err, out)
			}
		})
	}

	// The program must report the confinement frontend's usage exit code.
	out, err := program("exec").CombinedOutput()
	if exit, ok := err.(*exec.ExitError); !ok || exit.ExitCode() != 2 {
		t.Fatalf("wrapper: %v: %s", err, out)
	}
}

func assertHeartbeatStopped(t *testing.T, path string) {
	t.Helper()
	before, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	time.Sleep(100 * time.Millisecond)
	after, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if string(before) != string(after) {
		t.Fatal("descendant survived completion")
	}
}
