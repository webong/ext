// Package admission is CTO's side of ext.sandbox.admission/v1: it runs a consumer's selected runner,
// reads the sandbox report the runner sends before it executes guest code, decides with
// sandbox.Admit and approves or refuses. The consumer states what it accepts; it never reads
// the report before execution. See docs/adr-sandboxing.md, section 9.
package admission

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"strings"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge/processgraph"
	"github.com/webong/ext/src/cto/internal/processowner"
	"github.com/webong/ext/src/cto/sandbox"
)

var (
	// ErrUnavailable: the runner did not get as far as a usable report (it could not start,
	// exited, or failed before admission). Its diagnostics are in the message.
	ErrUnavailable = errors.New("unavailable")
	// ErrTimeout: TimeoutMs ended the run before the runner was admitted.
	ErrTimeout = errors.New("timeout")
	// ErrCanceled: the caller canceled the run before the runner was admitted.
	ErrCanceled = errors.New("canceled")
)

// Code returns the stable code of an error from Run: a sandbox code (invalid, denied,
// unsupported), unavailable, timeout or canceled.
func Code(err error) string {
	switch {
	case err == nil:
		return ""
	case errors.Is(err, ErrTimeout):
		return "timeout"
	case errors.Is(err, ErrCanceled):
		return "canceled"
	case errors.Is(err, ErrUnavailable):
		return "unavailable"
	}
	if code := sandbox.Code(err); code != "" {
		return code
	}
	return "unavailable"
}

// Run runs request's command under admission. It returns the admitted report and the command's
// result, or an error whose Code says why nothing ran: no guest code runs unless Admit accepts
// the report. After approval the command's own failure is a result, not an error.
func Run(ctx context.Context, request sandbox.AdmissionRequest) (sandbox.AdmissionResult, error) {
	if err := request.Validate(); err != nil {
		return sandbox.AdmissionResult{}, err
	}
	limit := request.MaxOutputBytes
	if limit == 0 {
		limit = sandbox.DefaultAdmissionOutput
	}
	runCtx, cancel := context.WithTimeout(ctx, time.Duration(request.TimeoutMs)*time.Millisecond)
	defer cancel()

	command := exec.Command(request.Path, request.Args...)
	command.Env = append([]string{}, request.Env...)
	command.Dir = request.Dir
	graph, err := processowner.Open()
	if err != nil {
		return sandbox.AdmissionResult{}, fmt.Errorf("%w: %v", ErrUnavailable, err)
	}
	defer graph.Close()
	input, stdin, err := os.Pipe()
	if err != nil {
		return sandbox.AdmissionResult{}, fmt.Errorf("%w: %v", ErrUnavailable, err)
	}
	defer input.Close()
	defer stdin.Close()
	stdout, outputPipe, err := os.Pipe()
	if err != nil {
		return sandbox.AdmissionResult{}, fmt.Errorf("%w: %v", ErrUnavailable, err)
	}
	defer stdout.Close()
	defer outputPipe.Close()
	stderr := &bounded{limit: limit}
	command.Stdin, command.Stdout, command.Stderr = input, outputPipe, stderr
	process, err := processgraph.Start(graph, command)
	if err != nil {
		return sandbox.AdmissionResult{}, fmt.Errorf("%w: %v", ErrUnavailable, err)
	}
	input.Close()
	outputPipe.Close()
	defer process.Close()
	// Wait concurrently: C closes descendants even when they inherit stdout.
	waited := make(chan error, 1)
	go func() { waited <- process.Wait(runCtx) }()
	stop := context.AfterFunc(runCtx, func() {
		stdin.Close()
		stdout.Close()
	})
	defer stop()

	reader := bufio.NewReader(stdout)
	report, err := sandbox.ReadAdmissionReport(reader)
	if errors.Is(err, io.EOF) {
		err = fmt.Errorf("%w: runner supplied no sandbox evidence", ErrUnavailable)
	}
	if err == nil {
		err = sandbox.Admit(report, request.Accept, request.Policy)
	}
	if err == nil {
		err = contextError(runCtx)
	} else if ctxErr := contextError(runCtx); ctxErr != nil {
		err = ctxErr // the report was cut short by the deadline or the caller
	}
	if err == nil {
		_, err = io.WriteString(stdin, sandbox.AdmissionApproval)
		if err != nil {
			err = fmt.Errorf("%w: %v", ErrUnavailable, err)
		}
	}
	stdin.Close()
	if err != nil {
		stdout.Close()
		_ = process.Close()
		<-waited
		if detail := strings.TrimSpace(string(stderr.data)); detail != "" {
			return sandbox.AdmissionResult{}, fmt.Errorf("%w: %s", err, detail)
		}
		return sandbox.AdmissionResult{}, err
	}

	output := &bounded{limit: limit}
	_, _ = io.Copy(output, reader)
	waitErr := <-waited
	result := sandbox.AdmissionResult{Report: report, Stdout: output.data, Stderr: stderr.data}
	if errors.Is(runCtx.Err(), context.DeadlineExceeded) {
		result.ExitCode, result.TimedOut = -1, true
		return result, nil
	}
	if err := ctx.Err(); err != nil {
		return sandbox.AdmissionResult{}, fmt.Errorf("%w after admission", ErrCanceled)
	}
	if waitErr != nil {
		var exit *processgraph.ExitError
		if !errors.As(waitErr, &exit) {
			return sandbox.AdmissionResult{}, fmt.Errorf("%w: %v", ErrUnavailable, waitErr)
		}
		result.ExitCode = exit.ExitCode()
	}
	return result, nil
}

func contextError(ctx context.Context) error {
	switch {
	case errors.Is(ctx.Err(), context.DeadlineExceeded):
		return fmt.Errorf("%w: the runner was not admitted within the time allowed", ErrTimeout)
	case ctx.Err() != nil:
		return ErrCanceled
	}
	return nil
}

// bounded keeps a prefix of what is written and drains the rest.
type bounded struct {
	limit int
	data  []byte
}

func (b *bounded) Write(p []byte) (int, error) {
	n := min(len(p), b.limit-len(b.data))
	b.data = append(b.data, p[:n]...)
	return len(p), nil
}
