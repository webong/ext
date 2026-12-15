package app

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"

	plugin "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/adapter"
	"github.com/webong/ext/src/ctn/internal/ctnverify"
	"github.com/webong/ext/src/ctn/internal/ctoadmission"
)

// evaluatorStore installs a fake evaluator adapter into a temporary shared store and
// returns the path of a log that records every operation the evaluator receives.
func evaluatorStore(t *testing.T) (string, func(name, kind, observe, run string, trust bool, evidence ...string) string) {
	t.Helper()
	if runtime.GOOS == "windows" {
		t.Skip("the fake evaluators are shell scripts")
	}
	home := t.TempDir()
	for _, key := range []string{"EXT_ADAPTER_HOME", "EXT_HOME"} {
		t.Setenv(key, "")
	}
	t.Setenv("EXT_HOME", home)
	install := func(name, kind, observe, run string, trust bool, evidence ...string) string {
		t.Helper()
		directory := filepath.Join(t.TempDir(), name)
		if err := os.MkdirAll(directory, 0o755); err != nil {
			t.Fatal(err)
		}
		log := filepath.Join(home, name+".log")
		manifest := "api_version = \"2.0\"\nname = \"" + name + "\"\nruntime = \"computer\"\nsurfaces = \"shell\"\nexecutable = \"ctx-" + name + "\"\n" +
			"capabilities = \"list,observe,validate,run,run-verified,doctor\"\nengine = \"evaluator\"\nrole = \"virtualizer\"\nsupports = \"" + kind + "\"\nselector_key = \"" + kind + "\"\n" +
			"computer_commands = \"" + name + "\"\nself_contained = \"true\"\n"
		report := validRunEvidence
		if len(evidence) != 0 {
			report = evidence[0]
		}
		gate := "exit 0"
		if report != "" {
			gate = "printf '%s\\n' '" + report + "'; IFS= read -r response && [ \"$response\" = run ] || exit 126; " +
				"echo executed >> '" + log + "'; " + run
		}
		script := "#!/bin/sh\necho \"$*\" >> '" + log + "'\ncase \"$1\" in\n" +
			"observe) echo '" + observe + "'; exit 0;;\nrun-verified) " + gate + ";;\n*) exit 0;;\nesac\n"
		if err := adapter.WriteKeyValueManifest(directory, manifest); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(directory, "ctx-"+name), []byte(script), 0o755); err != nil {
			t.Fatal(err)
		}
		store := adapter.NewStore(adapter.Home())
		installed, err := store.Install(directory)
		if err != nil {
			t.Fatal(err)
		}
		if trust {
			if err := store.Trust(installed); err != nil {
				t.Fatal(err)
			}
		}
		return log
	}
	return home, install
}

const (
	sandboxed        = `{"version":1,"contexts":[{"selection":"embedded","attributes":{"kind":"wasm","version":"1","isolation":"sandboxed","boundary":"runtime"}}]}`
	hostOnly         = `{"version":1,"contexts":[{"selection":"21","attributes":{"kind":"wasm","version":"1","isolation":"host","boundary":"process"}}]}`
	validRunEvidence = `{"boundary":"runtime","driver":"fixture","grant":{},"enforced":["filesystem","network.none","process","devices","environment","lifecycle.fresh"]}`
)

func contentFile(t *testing.T, name, data string) string {
	t.Helper()
	path := filepath.Join(t.TempDir(), name)
	if err := os.WriteFile(path, []byte(data), 0o644); err != nil {
		t.Fatal(err)
	}
	return path
}

func verify(t *testing.T, args ...string) (int, string, string) {
	t.Helper()
	return verifyWith(t, &standInCTO{t: t}, args...)
}

func verifyWith(t *testing.T, cto plugin.ReverseCaller, args ...string) (int, string, string) {
	t.Helper()
	var stdout, stderr bytes.Buffer
	ctx := context.Background()
	if cto != nil {
		ctx = plugin.WithReverse(ctx, cto)
	}
	code := RunContext(ctx, append([]string{"verify"}, args...), &stdout, &stderr)
	return code, stdout.String(), stderr.String()
}

// standInCTO plays CTO's cto.admission/v1 run for CTN's tests: it checks what
// CTN asks for, runs the command, and approves a runtime report with an empty,
// fully enforced grant. CTO's own admission is tested in src/cto; the ext
// acceptance test runs the two together.
type standInCTO struct {
	t       *testing.T
	refusal *plugin.RemoteError
}

func (c *standInCTO) Call(ctx context.Context, contract plugin.ContractRef, operation string, payload json.RawMessage) (json.RawMessage, error) {
	c.t.Helper()
	if contract != admissionContract || operation != ctoadmission.OperationRun {
		c.t.Errorf("CTN called %v %s", contract, operation)
		return nil, &plugin.RemoteError{Code: "invalid", Message: "wrong operation"}
	}
	var request map[string]json.RawMessage
	if err := json.Unmarshal(payload, &request); err != nil {
		c.t.Fatal(err)
	}
	if string(request["accept"]) != `["runtime","confined","container","kernel"]` || string(request["policy"]) != `{}` ||
		string(request["maxOutputBytes"]) != "4096" || string(request["timeoutMs"]) == "0" {
		c.t.Errorf("CTN's requirements: %s", payload)
	}
	var command ctoadmission.Request
	if err := json.Unmarshal(payload, &command); err != nil || !filepath.IsAbs(command.Path) || !filepath.IsAbs(command.Dir) || len(command.Env) == 0 {
		c.t.Errorf("CTN's command: %s, %v", payload, err)
	}
	if c.refusal != nil {
		return nil, c.refusal
	}
	cmd := exec.CommandContext(ctx, command.Path, command.Args...)
	cmd.Env, cmd.Dir = command.Env, command.Dir
	stdin, _ := cmd.StdinPipe()
	stdout, _ := cmd.StdoutPipe()
	var stderr bytes.Buffer
	cmd.Stderr = &stderr
	if err := cmd.Start(); err != nil {
		return nil, &plugin.RemoteError{Code: "unavailable", Message: err.Error()}
	}
	reader := bufio.NewReader(stdout)
	line, err := reader.ReadString('\n')
	if err != nil {
		stdin.Close()
		cmd.Wait()
		return nil, &plugin.RemoteError{Code: "unavailable", Message: "runner supplied no sandbox evidence: " + strings.TrimSpace(stderr.String())}
	}
	if strings.TrimSpace(line) != validRunEvidence {
		stdin.Close()
		cmd.Wait()
		return nil, &plugin.RemoteError{Code: "denied", Message: "the stand-in admits only the valid evidence"}
	}
	io.WriteString(stdin, "run\n")
	stdin.Close()
	output, _ := io.ReadAll(reader)
	cmd.Wait()
	var report ctoadmission.Report
	if err := json.Unmarshal([]byte(line), &report); err != nil {
		c.t.Fatal(err)
	}
	return json.Marshal(ctoadmission.Result{Report: report, ExitCode: cmd.ProcessState.ExitCode(), Stdout: output, Stderr: stderr.Bytes()})
}

func ran(log string) bool {
	data, err := os.ReadFile(log)
	return err == nil && strings.Contains(string(data), "\nexecuted\n")
}

func TestVerifyPassesContentThatRunsCleanlyInASandbox(t *testing.T) {
	_, install := evaluatorStore(t)
	log := install("wasm", "wasm", hostOnly, "exit 0", true)
	file := contentFile(t, "ok.wasm", "payload")
	code, stdout, stderr := verify(t, "--timeout", "10s", file)
	if code != exitPass || !strings.HasPrefix(stdout, "PASS ") || !strings.Contains(stdout, "isolation=sandboxed") || !strings.Contains(stdout, "boundary=runtime") || !strings.Contains(stdout, "engine=wasm") {
		t.Fatalf("%d %q %q", code, stdout, stderr)
	}
	// sha256("payload"), so the verdict names exactly what was checked.
	if !strings.Contains(stdout, "239f59ed55e7") {
		t.Fatalf("the digest is missing: %q", stdout)
	}
	data, _ := os.ReadFile(log)
	if !strings.Contains(string(data), "run-verified -- --timeout 10s -- "+file+"\nexecuted\n") || strings.Contains(string(data), "observe") {
		t.Fatalf("the evaluator got %q", data)
	}
}

func TestVerifyJSONCarriesTheVerdictAndTheDigest(t *testing.T) {
	_, install := evaluatorStore(t)
	install("wasm", "wasm", sandboxed, "exit 0", true)
	code, stdout, _ := verify(t, "--json", contentFile(t, "a.wasm", "payload"))
	var v ctnverify.Result
	if err := json.Unmarshal([]byte(stdout), &v); err != nil || code != 0 || v.Verdict != "PASS" || v.Isolation != "sandboxed" ||
		!strings.Contains(string(v.Sandbox), `"driver":"fixture"`) ||
		!strings.HasPrefix(v.Sha256, "239f59ed55e7") || len(v.Sha256) != 64 {
		t.Fatalf("%d %+v %v", code, v, err)
	}
}

func TestVerifyReportsContentThatFailsWithItsOwnExitStatus(t *testing.T) {
	_, install := evaluatorStore(t)
	install("wasm", "wasm", sandboxed, "echo boom >&2; exit 7", true)
	code, stdout, _ := verify(t, contentFile(t, "bad.wasm", "x"))
	if code != exitFail || !strings.HasPrefix(stdout, "FAIL ") || !strings.Contains(stdout, "boom") {
		t.Fatalf("%d %q", code, stdout)
	}
	code, stdout, _ = verify(t, "--json", contentFile(t, "bad2.wasm", "x"))
	var v ctnverify.Result
	if json.Unmarshal([]byte(stdout), &v); v.ExitCode != 7 || code != exitFail {
		t.Fatalf("the content's own status must be reported: %d %+v", code, v)
	}
}

func TestVerifyRunsNothingThatCTORefuses(t *testing.T) {
	for _, test := range []struct{ name, report, reason string }{
		{"discovery claim without evidence", "", "no sandbox evidence"},
		{"evidence the stand-in does not admit", strings.Replace(validRunEvidence, `"runtime"`, `"process"`, 1), "admits only the valid evidence"},
	} {
		t.Run(test.name, func(t *testing.T) {
			_, install := evaluatorStore(t)
			log := install("wasm", "wasm", sandboxed, "exit 0", true, test.report)
			code, stdout, _ := verify(t, contentFile(t, "x.wasm", "x"))
			if code != exitUnverified || !strings.Contains(stdout, test.reason) || ran(log) {
				t.Fatalf("%d %q ran=%v", code, stdout, ran(log))
			}
		})
	}
	t.Run("CTO's refusal is the reason", func(t *testing.T) {
		_, install := evaluatorStore(t)
		log := install("wasm", "wasm", sandboxed, "exit 0", true)
		refusal := &plugin.RemoteError{Code: "denied", Message: "sandbox: boundary not accepted"}
		code, stdout, _ := verifyWith(t, &standInCTO{t: t, refusal: refusal}, contentFile(t, "x.wasm", "x"))
		if code != exitUnverified || !strings.Contains(stdout, "boundary not accepted") || ran(log) {
			t.Fatalf("%d %q ran=%v", code, stdout, ran(log))
		}
	})
}

func TestVerifyOutsideExtHasNoControl(t *testing.T) {
	_, install := evaluatorStore(t)
	log := install("wasm", "wasm", sandboxed, "exit 0", true)
	code, stdout, _ := verifyWith(t, nil, contentFile(t, "x.wasm", "x"))
	if code != exitUnverified || !strings.Contains(stdout, "no control service") || ran(log) {
		t.Fatalf("%d %q", code, stdout)
	}
}

func TestVerifyPassesSelectionToTheRunner(t *testing.T) {
	_, install := evaluatorStore(t)
	log := install("wasm", "wasm", hostOnly, "exit 0", true)
	code, stdout, _ := verify(t, "--selection", "embedded", contentFile(t, "x.wasm", "x"))
	data, err := os.ReadFile(log)
	if code != exitPass || err != nil || !strings.HasPrefix(string(data), "run-verified embedded -- ") || !ran(log) {
		t.Fatalf("%d %q log=%q err=%v", code, stdout, data, err)
	}
}

func TestVerifyRefusesAnUntrustedEvaluator(t *testing.T) {
	_, install := evaluatorStore(t)
	log := install("wasm", "wasm", sandboxed, "exit 0", false)
	code, stdout, _ := verify(t, contentFile(t, "x.wasm", "x"))
	if _, err := os.Stat(log); code != exitUnverified || !strings.Contains(stdout, "not trusted") || !os.IsNotExist(err) {
		t.Fatalf("%d %q log stat=%v", code, stdout, err)
	}
}

func TestVerifyTreatsAnEvaluatorThatCannotRunTheInputAsUnverifiedNotFailed(t *testing.T) {
	_, install := evaluatorStore(t)
	install("wasm", "wasm", sandboxed, "echo 'is a web module' >&2; exit 126", true)
	code, stdout, _ := verify(t, contentFile(t, "web.wasm", "x"))
	if code != exitUnverified || !strings.HasPrefix(stdout, "UNSUPPORTED ") || !strings.Contains(stdout, "web module") {
		t.Fatalf("%d %q", code, stdout)
	}
}

func TestVerifyReportsATimeout(t *testing.T) {
	_, install := evaluatorStore(t)
	install("wasm", "wasm", sandboxed, "exit 124", true)
	code, stdout, _ := verify(t, "--timeout", "1s", contentFile(t, "slow.wasm", "x"))
	if code != exitTimeout || !strings.HasPrefix(stdout, "TIMEOUT ") {
		t.Fatalf("%d %q", code, stdout)
	}
}

func TestVerifyChoosesTheEvaluatorByExtensionAndNamesTheFileForEvm(t *testing.T) {
	_, install := evaluatorStore(t)
	wasmLog := install("wasm", "wasm", sandboxed, "exit 0", true)
	evmLog := install("evm", "evm", `{"version":1,"contexts":[{"selection":"prague","attributes":{"isolation":"sandboxed","boundary":"runtime"}}]}`, "exit 0", true)
	hexFile := contentFile(t, "code.hex", "602a")
	if code, stdout, _ := verify(t, hexFile); code != exitPass || !strings.Contains(stdout, "engine=evm") {
		t.Fatalf("%d %q", code, stdout)
	}
	data, _ := os.ReadFile(evmLog)
	if !strings.Contains(string(data), "-- @"+hexFile) {
		t.Fatalf("the evm evaluator reads a file given as @path: %q", data)
	}
	if ran(wasmLog) {
		t.Fatal("the wasm evaluator must not run evm content")
	}
	if code, _, stderr := verify(t, contentFile(t, "notes.txt", "x")); code != exitUsage || !strings.Contains(stderr, "--engine") {
		t.Fatalf("an unknown extension needs --engine: %d %q", code, stderr)
	}
	if code, _, _ := verify(t, "--engine", "wasm", contentFile(t, "notes.bin", "x")); code != exitPass {
		t.Fatalf("--engine overrides the extension: %d", code)
	}
}

func TestVerifyUsageAndMissingEvaluator(t *testing.T) {
	evaluatorStore(t)
	if code, _, stderr := verify(t); code != exitUsage || !strings.Contains(stderr, "usage") {
		t.Fatalf("%d %q", code, stderr)
	}
	if code, _, _ := verify(t, filepath.Join(t.TempDir(), "absent.wasm")); code != exitUsage {
		t.Fatalf("a missing file: %d", code)
	}
	if code, _, stderr := verify(t, contentFile(t, "x.wasm", "x")); code != exitUsage || !strings.Contains(stderr, "no evaluator adapter") {
		t.Fatalf("no evaluator installed: %d %q", code, stderr)
	}
	if code, _, _ := verify(t, "--timeout", "0s", contentFile(t, "y.wasm", "y")); code != exitUsage {
		t.Fatalf("a zero timeout: %d", code)
	}
}
