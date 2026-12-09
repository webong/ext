package pkgcmd

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"os/signal"
	"path/filepath"
	"reflect"
	"runtime"
	"strings"
	"sync"
	"time"

	"github.com/webong/ext/cmd/ext/internal/nativelib"
	"github.com/webong/ext/cmd/ext/internal/nativeplugin"
	"github.com/webong/ext/cmd/ext/internal/packagelock"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/plugin/host"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/store"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/storelayout"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

type commandWriter struct {
	mu  *sync.Mutex
	out io.Writer
}

func (w commandWriter) Write(p []byte) (int, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.out.Write(p)
}

// commandOutput adapts embedding callers' writers to OS handles. The CLI's
// actual streams pass straight through: no buffering or protocol on stdout.
func commandOutput(w io.Writer) (*os.File, func(), error) {
	if f, ok := w.(*os.File); ok {
		return f, func() {}, nil
	}
	r, p, err := os.Pipe()
	if err != nil {
		return nil, nil, err
	}
	done := make(chan struct{})
	go func() { defer close(done); defer r.Close(); _, _ = io.Copy(struct{ io.Writer }{w}, r) }()
	return p, func() { _ = p.Close(); <-done }, nil
}

func commandEnvironment(installed store.Installed, enginePath string, extra []string) []string {
	env := map[string]string{}
	for _, item := range append(os.Environ(), extra...) {
		key, value, ok := strings.Cut(item, "=")
		if ok && !strings.HasPrefix(key, "EXT_COMMAND_") {
			env[key] = value
		}
	}
	env["EXT_PLUGIN_LIBRARY"] = enginePath
	if env[nativelib.Ledger.Env] == "" {
		if p, err := nativelib.Resolve(nativelib.Ledger); err == nil {
			env[nativelib.Ledger.Env] = p
		}
	}
	env["EXT_COMMAND_ID"] = installed.Name()
	env["EXT_COMMAND_REVISION"] = installed.Manifest.Descriptor.Identity.Revision
	env["EXT_COMMAND_VERSION"] = installed.Version()
	if installed.Name() == "ext/ctx" {
		env["EXT_HOST_EXECUTABLE"], _ = os.Executable()
		env["EXT_PRODUCT_PREFIX"] = "ctx"
	}
	out := make([]string, 0, len(env))
	for k, v := range env {
		out = append(out, k+"="+v)
	}
	return out
}

// prepareCommandGraph holds the package writer only through review and C-owned
// snapshot/start. The returned graph owns the entire dependency closure.
func prepareCommandGraph(ctx context.Context, installed store.Installed, declared Declared, options host.Options, s *store.Store, trust *Trust, args []string, stdout, stderr io.Writer) (*nativeplugin.Graph, func(), error) {
	if options.Launch != nil || options.Reverse != nil || options.Registry != nil {
		return nil, nil, fmt.Errorf("command graphs require package entrypoints and declared routes")
	}
	if s == nil {
		var err error
		s, err = store.NewWithLayout(filepath.Dir(installed.Directory), store.Limits{}, storelayout.Ext())
		if err != nil {
			return nil, nil, err
		}
	}
	release, err := packagelock.Acquire(filepath.Dir(s.Root()))
	if err != nil {
		return nil, nil, err
	}
	defer release()
	if options.Verify != nil {
		if err = options.Verify(ctx); err != nil {
			return nil, nil, err
		}
	}
	current, err := s.Load(installed.Name())
	if err != nil {
		return nil, nil, err
	}
	if !reflect.DeepEqual(current.Manifest, installed.Manifest) {
		return nil, nil, fmt.Errorf("package changed after command discovery")
	}
	out, closeOut, err := commandOutput(stdout)
	if err != nil {
		return nil, nil, err
	}
	errs, closeErr, err := commandOutput(stderr)
	if err != nil {
		closeOut()
		return nil, nil, err
	}
	null, err := os.Open(os.DevNull)
	if err != nil {
		closeOut()
		closeErr()
		return nil, nil, err
	}
	cleanup := func() { null.Close(); closeOut(); closeErr() }
	fail := func(err error) (*nativeplugin.Graph, func(), error) { cleanup(); return nil, nil, err }
	fds, err := commandFDs(args, declared.FDFlags)
	if err != nil {
		return fail(err)
	}
	lib, err := nativeplugin.Open()
	if err != nil {
		return fail(err)
	}
	packages, err := lib.Open("store", map[string]any{"root": s.Root(), "layout": s.Layout()}, nil)
	if err != nil {
		return fail(err)
	}
	defer packages.Close()
	enginePath, err := nativeplugin.Path()
	if err != nil {
		return fail(err)
	}
	cwd, err := os.Getwd()
	if err != nil {
		return fail(err)
	}
	graph, err := nativeplugin.OpenGraph(ctx, lib, packages, nativeplugin.GraphOptions{
		RootID: installed.Name(), Contract: plugin.ContractRef{Name: Contract, Version: Version}, OS: runtime.GOOS, Arch: runtime.GOARCH, Layout: s.Layout(),
		Review: func(pm packagekit.Manifest) (string, error) {
			p, e := s.Load(pm.Name())
			if e != nil {
				return "", e
			}
			if trust != nil {
				scopeName := packageScope(p)
				if p.Name() == installed.Name() {
					scopeName = scope
				}
				ok, e := trust.trustedIn(p, scopeName)
				if e != nil {
					return "", e
				}
				if !ok {
					return "", fmt.Errorf("package %s is not approved", p.Name())
				}
			}
			return p.Digest()
		},
		Launch: func(pm packagekit.Manifest) (map[string]any, error) {
			p := store.Installed{Manifest: pm}
			declarations, e := Declare(p)
			if e != nil {
				return nil, e
			}
			socket := false
			for _, d := range declarations {
				if d.Transport == "socket" {
					socket = true
				}
			}
			if pm.Name() == installed.Name() {
				socket = declared.Transport == "socket"
			}
			launch := map[string]any{"kind": "process", "working_directory": cwd}
			if len(options.Env) > 0 {
				launch["environment"] = options.Env
			}
			if socket {
				launch["kind"] = "command"
				launch["environment"] = commandEnvironment(p, enginePath, options.Env)
				launch["standard"] = []uintptr{null.Fd(), errs.Fd(), errs.Fd()}
				if pm.Name() == installed.Name() {
					launch["standard"] = []uintptr{os.Stdin.Fd(), out.Fd(), errs.Fd()}
					if len(fds) > 0 {
						launch["extra_fds"] = fds
					}
				}
			}
			return launch, nil
		},
		Authorize: func(_ context.Context, _ plugin.Identity, _ plugin.Identity, req plugin.Request) error {
			if req.Parent == "" {
				return plugin.ErrDenied
			}
			return nil // C enforces the reviewed graph's declared route.
		},
	})
	if err != nil {
		return fail(err)
	}
	return graph, cleanup, nil
}

func runCommandGraph(installed store.Installed, declared Declared, options host.Options, s *store.Store, trust *Trust, args []string, stdout, stderr io.Writer) int {
	var streams sync.Mutex
	if _, ok := stdout.(*os.File); !ok {
		stdout = commandWriter{&streams, stdout}
	}
	if _, ok := stderr.(*os.File); !ok {
		stderr = commandWriter{&streams, stderr}
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt)
	defer stop()
	graph, cleanup, err := prepareCommandGraph(ctx, installed, declared, options, s, trust, args, stdout, stderr)
	if err != nil {
		fmt.Fprintf(stderr, "ext: %s: %v\n", declared.Name, err)
		return 1
	}
	defer cleanup()
	defer graph.Close()
	cwd, _ := os.Getwd()
	payload := request{Command: declared.Name, Args: args, Dir: cwd}
	if options.Authorize != nil {
		raw, _ := json.Marshal(payload)
		if err := options.Authorize(ctx, plugin.Request{Contract: plugin.ContractRef{Name: Contract, Version: Version}, Operation: Operation, Payload: raw}); err != nil {
			fmt.Fprintln(stderr, err)
			return 1
		}
	}
	timeout := options.Timeout
	if timeout <= 0 {
		timeout = host.DefaultTimeout
	}
	input := map[string]any{"call": map[string]any{"contract": plugin.ContractRef{Name: Contract, Version: Version}, "operation": Operation, "payload": payload}, "timeout_ms": timeout.Milliseconds()}
	var result plugin.Response
	var handlers library.Handlers
	var output *writer
	if declared.Transport != "socket" {
		output = newWriter(stdout, stderr)
		defer output.finish()
		input["progress"] = map[string]any{"events_per_second": OutputLimits.EventsPerSecond, "bytes_per_second": OutputLimits.BytesPerSecond}
		handlers = library.Handlers{"progress": func(raw json.RawMessage) (any, error) {
			var p plugin.Progress
			e := json.Unmarshal(raw, &p)
			if e == nil {
				output.event(p)
			}
			return nil, e
		}}
	}
	err = graph.Root.CallWith("call", input, &result, handlers)
	if err != nil {
		// C retains the child and reaps at most once. Preserve pipeline exit status
		// before closing the graph, which tears down every provider and snapshot.
		for until := time.Now().Add(200 * time.Millisecond); ctx.Err() == nil && time.Now().Before(until); {
			code := -1
			if e := graph.Root.Call("process_exit", nil, &code); e != nil {
				break
			}
			if code >= 0 {
				if code == 141 {
					return code
				}
				break
			}
			time.Sleep(5 * time.Millisecond)
		}
		fmt.Fprintf(stderr, "ext: %s: %v\n", declared.Name, err)
		return 1
	}
	if result.Error != nil {
		fmt.Fprintln(stderr, result.Error)
		return 1
	}
	var response response
	if err = json.Unmarshal(result.Payload, &response); err != nil {
		fmt.Fprintln(stderr, err)
		return 1
	}
	return response.Exit
}
