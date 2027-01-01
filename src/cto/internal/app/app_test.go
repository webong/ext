package app

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"testing"

	"github.com/webong/ext/src/cto/internal/rules"
)

func runCommand(args ...string) (int, string, string) {
	var stdout, stderr bytes.Buffer
	code := Run(context.Background(), "cto", args, nil, &stdout, &stderr)
	return code, stdout.String(), stderr.String()
}

func TestUsage(t *testing.T) {
	for _, args := range [][]string{
		nil,
		{"nope"},
		{"exec"},
		{"exec", "--grant", "g.json"},
		{"exec", "--launch-fd", "3", "--grant", "g.json"},
		{"exec", "--launch-fd", "3", "--", "/bin/true"},
	} {
		if code, _, _ := runCommand(args...); code != ExitUsage {
			t.Errorf("%q: exit %d, want %d", args, code, ExitUsage)
		}
	}
	if code, out, _ := runCommand("help"); code != 0 || !strings.Contains(out, "cto exec") {
		t.Errorf("help: %d %q", code, out)
	}
}

func TestGrantFileMustBeAPolicy(t *testing.T) {
	dir := t.TempDir()
	for name, body := range map[string]string{"not json": "{", "unknown field": `{"everything": true}`, "two values": `{} {}`} {
		path := filepath.Join(dir, "grant.json")
		if err := os.WriteFile(path, []byte(body), 0o600); err != nil {
			t.Fatal(err)
		}
		if code, _, _ := runCommand("exec", "--grant", path, "--", "/bin/true"); code != ExitUsage {
			t.Errorf("%s: exit %d", name, code)
		}
	}
}

func TestRefusedLaunchExits125(t *testing.T) {
	path := filepath.Join(t.TempDir(), "grant.json")
	// The guest's executable is not in the grant, so this is refused on every platform: with
	// denied where a driver exists, with unsupported where none does.
	if err := os.WriteFile(path, []byte(`{"network":{"mode":"none"}}`), 0o600); err != nil {
		t.Fatal(err)
	}
	code, _, stderr := runCommand("exec", "--grant", path, "--accept", "lifecycle.fresh", "--", "/bin/true")
	if code != ExitRefused || !strings.Contains(stderr, "cto exec:") {
		t.Errorf("exit %d, stderr %q", code, stderr)
	}
}

func TestCheckListsTheDrivers(t *testing.T) {
	code, out, _ := runCommand("check", "--json")
	if code != 0 {
		t.Fatalf("exit %d", code)
	}
	var got struct {
		Drivers []capabilities `json:"drivers"`
	}
	if err := json.Unmarshal([]byte(out), &got); err != nil {
		t.Fatal(err)
	}
	for _, c := range got.Drivers {
		if err := rules.Call("sandbox.capabilities.validate", c, nil); err != nil {
			t.Errorf("%s: %v", c.Driver, err)
		}
	}
	if code, out, _ := runCommand("check"); code != 0 || out == "" {
		t.Errorf("check: %d %q", code, out)
	}
}

// exec runs the program confined, passes its output and exit status on, and writes one status line.
func TestExecRunsAConfinedProgram(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("no descriptors to pass; see TestExecConfinesOnWindows")
	}
	var drivers []capabilities
	if err := rules.Call("sandbox_drivers", struct{}{}, &drivers); err != nil {
		t.Fatal(err)
	}
	if len(drivers) == 0 || !drivers[0].Classes["filesystem"].Enforced {
		t.Skip("nothing here confines a program")
	}
	cat, err := exec.LookPath("cat")
	if err == nil {
		cat, err = filepath.EvalSymlinks(cat)
	}
	if err != nil {
		t.Fatal(err)
	}
	dir, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	inside, outside := filepath.Join(dir, "inside"), filepath.Join(dir, "outside")
	for _, path := range []string{inside, outside} {
		if err := os.WriteFile(path, []byte("data"), 0o600); err != nil {
			t.Fatal(err)
		}
	}
	policy := fmt.Sprintf(`{"filesystem":[{"path":%q,"access":["read","execute"]},{"path":%q,"access":["read"]}]}`, filepath.Dir(cat), inside)
	grant := filepath.Join(dir, "grant.json")
	if err := os.WriteFile(grant, []byte(policy), 0o600); err != nil {
		t.Fatal(err)
	}
	run := func(args ...string) (code int, stdout, status string) {
		t.Helper()
		r, w, err := os.Pipe()
		if err != nil {
			t.Fatal(err)
		}
		defer r.Close()
		code, stdout, _ = runCommand(append([]string{"exec", "--status-fd", strconv.Itoa(int(w.Fd()))}, args...)...)
		w.Close()
		line, err := io.ReadAll(r)
		if err != nil {
			t.Fatal(err)
		}
		return code, stdout, string(line)
	}
	code, out, status := run("--grant", grant, "--accept", "lifecycle.fresh", "--", cat, inside)
	if code != 0 || out != "data" || !strings.HasPrefix(status, `{"report":{"boundary":"confined"`) || strings.Count(status, "\n") != 1 {
		t.Errorf("a granted file: exit %d, %q, status %q", code, out, status)
	}
	if code, out, _ = run("--grant", grant, "--accept", "lifecycle.fresh", "--", cat, outside); code != 1 || out != "" {
		t.Errorf("a file outside the grant: exit %d, %q", code, out)
	}
	if code, _, status = run("--grant", grant, "--", cat, inside); code != ExitRefused || status != "{\"code\":\"unsupported\"}\n" {
		t.Errorf("a lifecycle nobody enforces: exit %d, status %q", code, status)
	}
	// The whole launch over a descriptor, with a secret's value.
	env, err := exec.LookPath("env")
	if err == nil {
		env, err = filepath.EvalSymlinks(env)
	}
	if err != nil {
		t.Fatal(err)
	}
	launch := fmt.Sprintf(`{"grant":{"filesystem":[{"path":%q,"access":["read","execute"]}],"environment":{"secrets":[{"name":"TOKEN","ref":"test:token"}]}},
		"runner":["lifecycle.fresh"],"path":%q,"env":["LANG=C"],"secrets":{"TOKEN":"s3cret"}}`, filepath.Dir(env), env)
	r, w, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w.WriteString(launch); err != nil {
		t.Fatal(err)
	}
	w.Close()
	code, out, _ = run("--launch-fd", strconv.Itoa(int(r.Fd())))
	runtime.KeepAlive(r)
	if code != 0 || out != "LANG=C\nTOKEN=s3cret\n" {
		t.Errorf("a launch over a descriptor: exit %d, %q", code, out)
	}
}

func TestExecConfinesOnWindows(t *testing.T) {
	if runtime.GOOS != "windows" {
		t.Skip("Windows only")
	}
	system := filepath.Join(os.Getenv("SystemRoot"), "System32")
	secret := filepath.Join(t.TempDir(), "secret")
	if err := os.WriteFile(secret, []byte("data"), 0o600); err != nil {
		t.Fatal(err)
	}
	grant := filepath.Join(t.TempDir(), "grant.json")
	policy := fmt.Sprintf(`{"filesystem":[{"path":%q,"access":["read","execute"]}]}`, filepath.ToSlash(system))
	if err := os.WriteFile(grant, []byte(policy), 0o600); err != nil {
		t.Fatal(err)
	}
	cmd := filepath.Join(system, "cmd.exe")
	code, out, problem := runCommand("exec", "--grant", grant, "--accept", "lifecycle.fresh", "--", cmd, "/c", "echo", "confined")
	if code != 0 || strings.TrimSpace(out) != "confined" {
		t.Errorf("a granted program: exit %d, %q, %s", code, out, problem)
	}
	if code, out, _ = runCommand("exec", "--grant", grant, "--accept", "lifecycle.fresh", "--", cmd, "/c", "type", secret); code == 0 || out != "" {
		t.Errorf("a file outside the grant: exit %d, %q", code, out)
	}
}
