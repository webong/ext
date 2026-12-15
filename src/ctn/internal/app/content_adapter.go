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
	"github.com/webong/ext/src/ctn/internal/ctoadmission"
)

// CTN runs an evaluator only through CTO's cto.admission/v1, which ext routes to
// the CTO package because CTN's package requires it (docs/adr-sandboxing.md,
// section 9). CTO reads the runner's sandbox report and decides; CTN states what
// it accepts; containment says how the call reaches CTO. The wire is the contract in tests/fixtures/cto/admission/v1, and
// internal/ctoadmission is generated from it (scripts/contractgen.py): CTN imports
// nothing of CTO.
var admissionContract = plugin.ContractRef{Name: ctoadmission.ContractName, Version: ctoadmission.ContractVersion}

const (
	// runVerified is the evaluator operation that sends sandbox evidence and
	// waits for approval (docs/evaluator-adapters.md).
	runVerified = "run-verified"
	// keptOutputBytes is what CTN keeps of each output stream.
	keptOutputBytes = 4 << 10
)

// verificationBoundaries are the boundaries CTN accepts for verification. A
// plain or in-process runner is never accepted.
var verificationBoundaries = []ctoadmission.Boundary{
	ctoadmission.BoundaryRuntime, ctoadmission.BoundaryConfined, ctoadmission.BoundaryContainer, ctoadmission.BoundaryKernel,
}

// evaluatorBackend wraps the selected evaluator adapter as a content.Backend.
type evaluatorBackend struct {
	adapter *adapter.Adapter
	prefix  string
	// caller reaches cto.admission/v1 (see containment).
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
	request := ctoadmission.Request{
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
	request.TimeoutMs = int(max(time.Until(deadline).Milliseconds(), 1))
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
	raw, err := b.caller.Call(callCtx, admissionContract, ctoadmission.OperationRun, payload)
	if err != nil {
		var remote *plugin.RemoteError
		if errors.As(err, &remote) {
			return content.Run{}, fmt.Errorf("%s", remote.Message)
		}
		return content.Run{}, err
	}
	var result ctoadmission.Result
	if err := json.Unmarshal(raw, &result); err != nil {
		return content.Run{}, fmt.Errorf("malformed admission result: %w", err)
	}
	if result.Report.Boundary == "" {
		return content.Run{}, errors.New("admission result carries no report")
	}
	sandbox, err := json.Marshal(result.Report)
	if err != nil {
		return content.Run{}, err
	}
	output := result.Stdout
	if result.ExitCode != 0 {
		output = append(append([]byte{}, output...), result.Stderr...)
	}
	return content.Run{
		Boundary: string(result.Report.Boundary),
		Sandbox:  sandbox,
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
