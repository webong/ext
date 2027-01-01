package admission

import (
	"bufio"
	"context"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/webong/ext/src/cto/internal/sandboxadmission"
)

const evidence = `{"boundary":"runtime","driver":"fixture","grant":{},"enforced":["filesystem","network.none","process","devices","environment","lifecycle.fresh"]}`

// The test binary is its own runner: with CTO_TEST_RUNNER set it plays one of the runners below
// instead of running the tests.
func TestMain(m *testing.M) {
	if mode := os.Getenv("CTO_TEST_RUNNER"); mode != "" {
		os.Exit(runner(mode))
	}
	if os.Getenv("EXT_COMMAND_ID") == "test/admission" {
		os.Exit(cliFixture())
	}
	os.Exit(m.Run())
}

func runner(mode string) int {
	if mode == "heartbeat" {
		for {
			if err := os.WriteFile(os.Getenv("CTO_HEARTBEAT"), []byte(time.Now().String()), 0600); err != nil {
				return 91
			}
			time.Sleep(10 * time.Millisecond)
		}
	}
	if strings.HasSuffix(mode, "-child") {
		child := exec.Command(os.Args[0])
		child.Env = []string{"CTO_TEST_RUNNER=heartbeat", "CTO_HEARTBEAT=" + os.Getenv("CTO_HEARTBEAT")}
		child.Stdout, child.Stderr = os.Stdout, os.Stderr
		if err := child.Start(); err != nil {
			return 92
		}
		deadline := time.Now().Add(5 * time.Second)
		for {
			if _, err := os.Stat(os.Getenv("CTO_HEARTBEAT")); err == nil {
				break
			}
			if time.Now().After(deadline) {
				return 93
			}
			time.Sleep(time.Millisecond)
		}
		mode = strings.TrimSuffix(mode, "-child")
	}
	report := evidence
	switch mode {
	case "no-evidence":
		fmt.Fprintln(os.Stderr, "cannot prepare x.wasm")
		return 1
	case "malformed":
		report = "{not JSON}"
	case "process":
		report = strings.Replace(evidence, `"runtime"`, `"process"`, 1)
	case "children":
		report = strings.Replace(evidence, `"grant":{}`, `"grant":{"process":{"children":true}}`, 1)
	case "silent":
		time.Sleep(time.Minute)
		return 0
	}
	fmt.Println(report)
	line, err := bufio.NewReader(os.Stdin).ReadString('\n')
	if err != nil || line != approval {
		return 99 // refused: no guest code runs
	}
	if marker := os.Getenv("CTO_EXECUTED"); marker != "" {
		if err := os.WriteFile(marker, []byte("executed"), 0600); err != nil {
			return 94
		}
	}
	switch mode {
	case "slow":
		time.Sleep(time.Minute)
	case "noisy":
		fmt.Print(strings.Repeat("x", 10000))
	case "fail":
		fmt.Println("assertion failed")
		fmt.Fprintln(os.Stderr, "boom")
		return 7
	default:
		fmt.Println("executed", os.Getenv("CTO_TEST_SEEN"))
	}
	return 0
}

func request(t *testing.T, mode string) sandboxadmission.Request {
	t.Helper()
	self, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	return sandboxadmission.Request{
		Path:      self,
		Env:       []string{"CTO_TEST_RUNNER=" + mode, "CTO_TEST_SEEN=yes"},
		Accept:    []sandboxadmission.Boundary{sandboxadmission.BoundaryRuntime, sandboxadmission.BoundaryConfined, sandboxadmission.BoundaryContainer, sandboxadmission.BoundaryKernel},
		TimeoutMs: 20000,
	}
}

func TestAdmittedRunReturnsOutputAndReport(t *testing.T) {
	result, err := Run(context.Background(), request(t, "ok"))
	if err != nil || result.ExitCode != 0 || string(result.Stdout) != "executed yes\n" || result.Report.Boundary != sandboxadmission.BoundaryRuntime || result.Report.Driver != "fixture" {
		t.Fatalf("result = %+v, %v", result, err)
	}
}

func TestContentFailureIsAResult(t *testing.T) {
	result, err := Run(context.Background(), request(t, "fail"))
	if err != nil || result.ExitCode != 7 || string(result.Stdout) != "assertion failed\n" || string(result.Stderr) != "boom\n" {
		t.Fatalf("result = %+v, %v", result, err)
	}
}

func TestRefusalsRunNothing(t *testing.T) {
	for _, test := range []struct{ mode, code, message string }{
		{"no-evidence", "unavailable", "no sandbox evidence: cannot prepare x.wasm"},
		{"malformed", "invalid", "malformed admission report"},
		{"process", "denied", "boundary not accepted"},
		{"children", "denied", "exceeds the policy (process)"},
	} {
		t.Run(test.mode, func(t *testing.T) {
			result, err := Run(context.Background(), request(t, test.mode))
			if Code(err) != test.code || !strings.Contains(fmt.Sprint(err), test.message) || result.Stdout != nil {
				t.Fatalf("result = %+v, err = %v (code %q)", result, err, Code(err))
			}
		})
	}
}

func TestBoundaryOutsideTheAcceptedSetIsDenied(t *testing.T) {
	r := request(t, "ok")
	r.Accept = []sandboxadmission.Boundary{sandboxadmission.BoundaryKernel}
	if _, err := Run(context.Background(), r); Code(err) != "denied" {
		t.Fatalf("err = %v", err)
	}
}

func TestTimeouts(t *testing.T) {
	r := request(t, "silent")
	r.TimeoutMs = 300
	if _, err := Run(context.Background(), r); Code(err) != "timeout" {
		t.Fatalf("before admission: %v", err)
	}
	r = request(t, "slow")
	r.TimeoutMs = 2000
	result, err := Run(context.Background(), r)
	if err != nil || !result.TimedOut || result.ExitCode != -1 {
		t.Fatalf("after admission: %+v, %v", result, err)
	}
}

func TestCancellation(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	time.AfterFunc(200*time.Millisecond, cancel)
	if _, err := Run(ctx, request(t, "silent")); Code(err) != "canceled" {
		t.Fatalf("err = %v", err)
	}
}

func TestOutputIsBounded(t *testing.T) {
	r := request(t, "noisy")
	r.MaxOutputBytes = 100
	result, err := Run(context.Background(), r)
	if err != nil || len(result.Stdout) != 100 || result.ExitCode != 0 {
		t.Fatalf("result = %d bytes, %+v, %v", len(result.Stdout), result.ExitCode, err)
	}
}

func TestInvalidRequest(t *testing.T) {
	if _, err := Run(context.Background(), sandboxadmission.Request{Path: "relative"}); Code(err) != "invalid" {
		t.Fatalf("err = %v", err)
	}
	var _ io.Writer = &bounded{}
}

// The child keeps inherited output open. C must reap the runner and stop the
// entire process group/job, including after an ordinary successful exit.
func TestDescendantCleanup(t *testing.T) {
	for _, mode := range []string{"ok-child", "process-child", "slow-child"} {
		t.Run(mode, func(t *testing.T) {
			heartbeat := filepath.Join(t.TempDir(), "heartbeat")
			r := request(t, mode)
			r.Env = append(r.Env, "CTO_HEARTBEAT="+heartbeat)
			r.TimeoutMs = 1500
			result, err := Run(context.Background(), r)
			switch mode {
			case "ok-child":
				if err != nil || result.ExitCode != 0 || result.TimedOut {
					t.Fatalf("%+v: %v", result, err)
				}
			case "process-child":
				if Code(err) != "denied" {
					t.Fatal(err)
				}
			case "slow-child":
				if err != nil || !result.TimedOut {
					t.Fatalf("%+v: %v", result, err)
				}
			}
			assertHeartbeatStopped(t, heartbeat)
		})
	}
}
