package app

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"time"

	plugin "github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/adapter"
	"github.com/webong/ext/src/ctn/internal/content"
)

// CTN runs an evaluator only through CTO's cto.admission/v1, which ext routes to
// the CTO package because CTN's package requires it (docs/adr-sandboxing.md,
// section 9). CTO reads the runner's sandbox report and decides; CTN states what
// it accepts. CTN and CTO never import each other, so these are CTN's copies of
// the wire, held to CTO's fixtures (src/cto/sandbox/testdata/v1).
var admissionContract = plugin.ContractRef{Name: "cto.admission", Version: "v1"}

const (
	admissionOperation = "run"
	// runVerified is the evaluator operation that sends sandbox evidence and
	// waits for approval (docs/evaluator-adapters.md).
	runVerified = "run-verified"
	// keptOutputBytes is what CTN keeps of each output stream.
	keptOutputBytes = 4 << 10
)

// verificationBoundaries are the boundaries CTN accepts for verification. A
// plain or in-process runner is never accepted.
var verificationBoundaries = []string{"runtime", "confined", "container", "kernel"}

// admissionRequest is CTN's side of a cto.admission/v1 run request. Policy is
// always empty: verification allows the content no host access at all.
type admissionRequest struct {
	Path           string   `json:"path"`
	Args           []string `json:"args,omitempty"`
	Env            []string `json:"env,omitempty"`
	Dir            string   `json:"dir,omitempty"`
	Accept         []string `json:"accept"`
	Policy         struct{} `json:"policy"`
	TimeoutMs      int64    `json:"timeoutMs"`
	MaxOutputBytes int      `json:"maxOutputBytes,omitempty"`
}

// admissionResult is CTN's side of a cto.admission/v1 run result. CTN reads the
// boundary and keeps the report as CTO sent it.
type admissionResult struct {
	Report   json.RawMessage `json:"report"`
	ExitCode int             `json:"exitCode"`
	Stdout   []byte          `json:"stdout,omitempty"`
	Stderr   []byte          `json:"stderr,omitempty"`
	TimedOut bool            `json:"timedOut,omitempty"`
}

// errNoContainment is returned when ctn runs outside ext, with nothing to route
// the admission call to.
var errNoContainment = errors.New("no containment service: run ctn through ext, which routes cto.admission/v1 to the CTO package")

// evaluatorBackend wraps the selected evaluator adapter as a content.Backend.
type evaluatorBackend struct {
	adapter *adapter.Adapter
	prefix  string
	// caller reaches CTO's cto.admission/v1; nil outside ext.
	caller plugin.ReverseCaller
}

func (b *evaluatorBackend) Name() string {
	return b.adapter.Manifest.Name
}

func (b *evaluatorBackend) Run(ctx context.Context, file, selection string, timeout time.Duration) (content.Run, error) {
	if b.caller == nil {
		return content.Run{}, errNoContainment
	}
	command, err := b.adapter.Command(adapter.Invocation{
		Operation: runVerified,
		Selection: selection,
		Arguments: []string{"--timeout", timeout.String(), "--", b.prefix + file},
	})
	if err != nil {
		return content.Run{}, err
	}
	request := admissionRequest{
		Path:           command.Path,
		Args:           command.Args[1:],
		Env:            command.Env,
		Dir:            command.Dir,
		Accept:         verificationBoundaries,
		MaxOutputBytes: keptOutputBytes,
	}
	if request.Path, err = filepath.Abs(request.Path); err != nil {
		return content.Run{}, err
	}
	if request.Env == nil {
		request.Env = os.Environ()
	}
	if request.Dir == "" {
		if request.Dir, err = os.Getwd(); err != nil {
			return content.Run{}, err
		}
	}
	// CTO bounds preparation, admission and execution; the call outlives that
	// bound slightly, so a run that hits it still returns its result.
	deadline, ok := ctx.Deadline()
	if !ok {
		deadline = time.Now().Add(timeout)
	}
	request.TimeoutMs = max(time.Until(deadline).Milliseconds(), 1)
	payload, err := json.Marshal(request)
	if err != nil {
		return content.Run{}, err
	}
	callCtx, cancel := context.WithDeadline(context.WithoutCancel(ctx), deadline.Add(5*time.Second))
	defer cancel()
	stop := context.AfterFunc(ctx, func() {
		if !errors.Is(ctx.Err(), context.DeadlineExceeded) {
			cancel() // the caller gave up; a deadline is CTO's to enforce
		}
	})
	defer stop()
	raw, err := b.caller.Call(callCtx, admissionContract, admissionOperation, payload)
	if err != nil {
		var remote *plugin.RemoteError
		if errors.As(err, &remote) {
			return content.Run{}, fmt.Errorf("%s", remote.Message)
		}
		return content.Run{}, err
	}
	var result admissionResult
	if err := json.Unmarshal(raw, &result); err != nil {
		return content.Run{}, fmt.Errorf("malformed admission result: %w", err)
	}
	var report struct {
		Boundary string `json:"boundary"`
	}
	if err := json.Unmarshal(result.Report, &report); err != nil || report.Boundary == "" {
		return content.Run{}, errors.New("admission result carries no report")
	}
	output := result.Stdout
	if result.ExitCode != 0 {
		output = append(append([]byte{}, output...), result.Stderr...)
	}
	return content.Run{
		Boundary: report.Boundary,
		Sandbox:  result.Report,
		ExitCode: result.ExitCode,
		Output:   []byte(strings.ToValidUTF8(string(output), "?")),
		TimedOut: result.TimedOut,
	}, nil
}

type evaluatorPolicy struct {
	store *adapter.Store
}

func (p *evaluatorPolicy) IsTrusted(backend content.Backend) bool {
	b, ok := backend.(*evaluatorBackend)
	return ok && p.store.AssertTrusted(b.adapter) == nil
}
