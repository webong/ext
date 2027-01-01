// Package processgraph binds ordinary command nodes of the C execution graph.
// Go adapts streams and policy; C alone starts, kills and reaps processes.
package processgraph

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"strings"
	"sync"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

type ExitError struct{ Code int }

func (e *ExitError) Error() string { return fmt.Sprintf("exit status %d", e.Code) }
func (e *ExitError) ExitCode() int { return e.Code }

type Process struct {
	object *library.Object
	id     uint64
	once   sync.Once
	err    error
	finish func() error
}

// Start treats cmd only as a launch specification; it never calls exec.Cmd's
// process methods. The caller must keep the object alive until Close returns.
// Path, Args[1:], Env, Dir and streams are used. C supplies process groups/jobs;
// Go Cancel, SysProcAttr and WaitDelay hooks are not executed. Cancellation is
// passed to Wait/Run. ExtraFiles map to child descriptors 3 onward.
func Start(object *library.Object, cmd *exec.Cmd) (*Process, error) {
	return start(object, cmd, options{})
}

// StartConfined starts cmd in the sandbox given: the JSON value process_start takes, with a grant
// (lib/pledge/services.md, "Confined launches"). The engine refuses what this machine cannot enforce, and
// nothing runs then. cmd.Env is the program's environment before the grant's own entries, and nothing is
// taken from this process's.
func StartConfined(object *library.Object, cmd *exec.Cmd, sandbox any) (*Process, error) {
	if sandbox == nil {
		return nil, errors.New("a sandbox is required")
	}
	return start(object, cmd, options{sandbox: sandbox})
}

type options struct {
	artifact         string
	externalLiveness bool
	sandbox          any
}

func start(object *library.Object, cmd *exec.Cmd, o options) (*Process, error) {
	if cmd == nil || len(cmd.Args) == 0 {
		return nil, errors.New("command arguments required")
	}
	if cmd.Err != nil {
		return nil, cmd.Err
	}
	var files []*os.File
	var drains []<-chan error
	var writerMu sync.Mutex
	var readers []*os.File
	cleanup := func() error {
		var failure error
		timer := time.AfterFunc(2*time.Second, func() {
			for _, f := range readers {
				_ = f.Close()
			}
		})
		defer timer.Stop()
		for _, f := range files {
			_ = f.Close()
		}
		for _, done := range drains {
			failure = errors.Join(failure, <-done)
		}
		return failure
	}
	// Only output readers are joined: arbitrary embedding input readers cannot
	// be interrupted. Closing their pipe guarantees they cannot hold a child.
	stream := func(value any, input bool) (*os.File, error) {
		if f, ok := value.(*os.File); ok && f != nil {
			return f, nil
		}
		if value == nil {
			flags := os.O_WRONLY
			if input {
				flags = os.O_RDONLY
			}
			f, e := os.OpenFile(os.DevNull, flags, 0)
			if e == nil {
				files = append(files, f)
			}
			return f, e
		}
		rd, wr, e := os.Pipe()
		if e != nil {
			return nil, e
		}
		if input {
			files = append(files, rd, wr)
			go func() { defer wr.Close(); _, _ = io.Copy(wr, value.(io.Reader)) }()
			return rd, nil
		}
		files = append(files, wr)
		readers = append(readers, rd)
		done := make(chan error, 1)
		drains = append(drains, done)
		go func() {
			defer rd.Close()
			_, err := io.Copy(lockedWriter{&writerMu, value.(io.Writer)}, rd)
			done <- err
		}()
		return wr, nil
	}
	in, e := stream(cmd.Stdin, true)
	if e != nil {
		cleanup()
		return nil, e
	}
	out, e := stream(cmd.Stdout, false)
	if e != nil {
		cleanup()
		return nil, e
	}
	failure, e := stream(cmd.Stderr, false)
	if e != nil {
		cleanup()
		return nil, e
	}
	args := append([]string{}, cmd.Args[1:]...)
	// The engine takes KEY=VALUE entries only. Windows also keeps each drive's current directory
	// in the environment, as "=C:=C:\dir", which is no variable and the engine refuses.
	env := make([]string, 0, len(cmd.Environ()))
	for _, kv := range cmd.Environ() {
		if !strings.HasPrefix(kv, "=") {
			env = append(env, kv)
		}
	}
	config := map[string]any{"executable": cmd.Path, "arguments": args, "environment": env, "standard": []uintptr{in.Fd(), out.Fd(), failure.Fd()}}
	if o.sandbox != nil {
		config["environment"] = append([]string{}, cmd.Env...)
		config["sandbox"] = o.sandbox
	}
	if o.externalLiveness {
		config["external_liveness"] = true
	}
	if o.artifact != "" {
		config["artifact"] = o.artifact
	}
	if cmd.Dir != "" {
		config["directory"] = cmd.Dir
	}
	extras := []uintptr{}
	for _, f := range cmd.ExtraFiles {
		if f == nil {
			cleanup()
			return nil, errors.New("nil extra file")
		}
		extras = append(extras, f.Fd())
	}
	config["extra_fds"] = extras
	p := &Process{object: object, finish: cleanup}
	if e = object.Call("process_start", config, &p.id); e != nil {
		cleanup()
		return nil, e
	}
	// Child has its own handles; close our pipe ends now so EOF reaches readers.
	// Input's write end remains with the copying goroutine until Close.
	for _, f := range files {
		if f == in || f == out || f == failure {
			_ = f.Close()
		}
	}
	return p, nil
}
func (p *Process) Close() error {
	p.once.Do(func() {
		p.err = p.object.Call("process_close", map[string]any{"id": p.id}, nil)
		p.err = errors.Join(p.err, p.finish())
	})
	return p.err
}
func (p *Process) Wait(ctx context.Context) error {
	ticker := time.NewTicker(10 * time.Millisecond)
	defer ticker.Stop()
	for {
		if e := ctx.Err(); e != nil {
			_ = p.Close()
			return e
		}
		var state struct {
			Exit int `json:"exit"`
		}
		if e := p.object.Call("process_poll", map[string]any{"id": p.id}, &state); e != nil {
			_ = p.Close()
			return e
		}
		if state.Exit >= 0 {
			e := p.Close()
			if state.Exit != 0 {
				return &ExitError{state.Exit}
			}
			return e
		}
		select {
		case <-ctx.Done():
		case <-ticker.C:
		}
	}
}
func Run(ctx context.Context, object *library.Object, cmd *exec.Cmd) error {
	if e := ctx.Err(); e != nil {
		return e
	}
	p, e := Start(object, cmd)
	if e != nil {
		return e
	}
	return p.Wait(ctx)
}

// Boundary is what confines the process, by whom, and every class left unenforced: the engine's report.
func (p *Process) Boundary() (json.RawMessage, error) {
	var report json.RawMessage
	err := p.object.Call("process_boundary", map[string]any{"id": p.id}, &report)
	return report, err
}

func (p *Process) PID() (uint64, error) {
	var state struct {
		PID uint64 `json:"pid"`
	}
	e := p.object.Call("process_poll", map[string]any{"id": p.id}, &state)
	return state.PID, e
}

// RunArtifact associates a host-selected launcher (including script interpreters)
// with a reviewed artifact. The scope validates the artifact; launcher selection
// and argument construction remain host policy, never guest-supplied authority.
func RunArtifact(ctx context.Context, object *library.Object, artifact string, cmd *exec.Cmd) error {
	if e := ctx.Err(); e != nil {
		return e
	}
	p, e := start(object, cmd, options{artifact: artifact})
	if e != nil {
		return e
	}
	return p.Wait(ctx)
}

// StartSupervised starts a worker that already owns a private parent-liveness
// channel. Its caller must close that channel and join the worker on shutdown.
// This prevents a second parent-death guard from preempting its cleanup.
func StartSupervised(object *library.Object, cmd *exec.Cmd) (*Process, error) {
	return start(object, cmd, options{externalLiveness: true})
}

type lockedWriter struct {
	mu  *sync.Mutex
	out io.Writer
}

func (w lockedWriter) Write(p []byte) (int, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.out.Write(p)
}
