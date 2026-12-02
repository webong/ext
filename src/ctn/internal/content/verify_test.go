package content

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"testing"
	"time"
)

// fakeBackend is a test backend whose containment service admits it unless
// refused is set.
type fakeBackend struct {
	name    string
	script  string
	refused bool
}

func (b *fakeBackend) Name() string { return b.name }

func (b *fakeBackend) Run(ctx context.Context, _, _ string, _ time.Duration) (Run, error) {
	if b.refused {
		return Run{}, errors.New("not sandboxed")
	}
	admitted := Run{Boundary: "runtime", Sandbox: json.RawMessage(`{"boundary":"runtime"}`)}
	switch b.script {
	case "exit 0":
		admitted.Output = []byte("output")
	case "exit 7":
		admitted.ExitCode, admitted.Output = 7, []byte("boom")
	case "exit 124":
		admitted.ExitCode, admitted.Output = 124, []byte("slow")
	case "timed out":
		admitted.ExitCode, admitted.TimedOut = -1, true
	case "hang":
		<-ctx.Done()
		return Run{}, ctx.Err()
	default:
		return Run{}, errors.New("unknown script")
	}
	return admitted, nil
}

// fakePolicy is a test policy that trusts everything or nothing.
type fakePolicy struct {
	trusted bool
}

func (p *fakePolicy) IsTrusted(backend Backend) bool { return p.trusted }

func writeContent(t *testing.T, name string, data []byte) string {
	t.Helper()
	dir := t.TempDir()
	path := filepath.Join(dir, name)
	if err := os.WriteFile(path, data, 0o644); err != nil {
		t.Fatal(err)
	}
	return path
}

func TestVerifyPasses(t *testing.T) {
	file := writeContent(t, "test.wasm", []byte("content"))
	backend := &fakeBackend{name: "wasm", script: "exit 0"}
	policy := &fakePolicy{trusted: true}
	result, err := Verify(context.Background(), file, "", backend, policy, Limits{}, 30*time.Second, nil)
	if err != nil {
		t.Fatal(err)
	}
	if result.Verdict != VerdictPass || result.Isolation != "sandboxed" || result.Boundary != "runtime" || string(result.Sandbox) != `{"boundary":"runtime"}` {
		t.Fatalf("result = %+v, want an admitted PASS", result)
	}
	if result.SHA256 == "" {
		t.Fatal("sha256 is empty")
	}
	if result.Backend != "wasm" {
		t.Fatalf("backend = %q, want wasm", result.Backend)
	}
	if result.ExitCode != 0 {
		t.Fatalf("exit code = %d, want 0", result.ExitCode)
	}
}

func TestVerifyFails(t *testing.T) {
	file := writeContent(t, "test.wasm", []byte("content"))
	backend := &fakeBackend{name: "wasm", script: "exit 7"}
	policy := &fakePolicy{trusted: true}
	result, err := Verify(context.Background(), file, "", backend, policy, Limits{}, 30*time.Second, nil)
	if err != nil {
		t.Fatal(err)
	}
	if result.Verdict != VerdictFail {
		t.Fatalf("verdict = %v, want FAIL", result.Verdict)
	}
	if result.ExitCode != 7 {
		t.Fatalf("exit code = %d, want 7", result.ExitCode)
	}
}

func TestVerifyTimeout(t *testing.T) {
	file := writeContent(t, "test.wasm", []byte("content"))
	backend := &fakeBackend{name: "wasm", script: "hang"}
	policy := &fakePolicy{trusted: true}
	ctx, cancel := context.WithTimeout(context.Background(), 50*time.Millisecond)
	defer cancel()
	result, err := Verify(ctx, file, "", backend, policy, Limits{}, 30*time.Second, nil)
	if err != nil {
		t.Fatal(err)
	}
	if result.Verdict != VerdictTimeout {
		t.Fatalf("verdict = %v, want TIMEOUT", result.Verdict)
	}
}

func TestVerifyTimedOutAfterAdmission(t *testing.T) {
	file := writeContent(t, "test.wasm", []byte("content"))
	result, err := Verify(context.Background(), file, "", &fakeBackend{name: "wasm", script: "timed out"}, &fakePolicy{trusted: true}, Limits{}, time.Second, nil)
	if err != nil || result.Verdict != VerdictTimeout || result.Boundary != "runtime" {
		t.Fatalf("result = %+v, %v", result, err)
	}
}

func TestVerifyUntrusted(t *testing.T) {
	file := writeContent(t, "test.wasm", []byte("content"))
	backend := &fakeBackend{name: "wasm", script: "exit 0"}
	policy := &fakePolicy{trusted: false}
	result, err := Verify(context.Background(), file, "", backend, policy, Limits{}, 30*time.Second, nil)
	if err != nil {
		t.Fatal(err)
	}
	if result.Verdict != VerdictUnsupported {
		t.Fatalf("verdict = %v, want UNSUPPORTED", result.Verdict)
	}
}

func TestVerifyNotSandboxed(t *testing.T) {
	file := writeContent(t, "test.wasm", []byte("content"))
	backend := &fakeBackend{name: "wasm", script: "exit 0", refused: true}
	policy := &fakePolicy{trusted: true}
	result, err := Verify(context.Background(), file, "", backend, policy, Limits{}, 30*time.Second, nil)
	if err != nil {
		t.Fatal(err)
	}
	if result.Verdict != VerdictUnsupported || result.Reason != "not sandboxed" || result.Sandbox != nil || result.Isolation != "" {
		t.Fatalf("result = %+v, want a refused UNSUPPORTED", result)
	}
}

func TestVerifyObserver(t *testing.T) {
	file := writeContent(t, "test.wasm", []byte("content"))
	backend := &fakeBackend{name: "wasm", script: "exit 0"}
	policy := &fakePolicy{trusted: true}
	var started, completed bool
	observer := &testObserver{
		onStarted:   func(s string) { started = true },
		onCompleted: func(r *Result) { completed = true },
	}
	result, err := Verify(context.Background(), file, "", backend, policy, Limits{}, 30*time.Second, observer)
	if err != nil {
		t.Fatal(err)
	}
	if !started {
		t.Fatal("observer Started not called")
	}
	if !completed {
		t.Fatal("observer Completed not called")
	}
	if result.Verdict != VerdictPass {
		t.Fatalf("verdict = %v, want PASS", result.Verdict)
	}
}

type testObserver struct {
	onStarted   func(string)
	onCompleted func(*Result)
}

func (o *testObserver) Started(backend string) {
	if o.onStarted != nil {
		o.onStarted(backend)
	}
}

func (o *testObserver) Completed(result *Result) {
	if o.onCompleted != nil {
		o.onCompleted(result)
	}
}
