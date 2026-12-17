// Package host opens an installed package as a running plugin and calls it by
// dotted method name. It composes the store (verified content), the C engine's
// process runtime (launch, stderr capture, drain) and its session (handshake,
// admission); it chooses no install location and grants no authority beyond the
// descriptor the caller reviewed.
package host

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/host/store"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"path/filepath"
	"strings"
	"time"
)

// DefaultTimeout bounds handshake and calls without an earlier caller deadline.
const DefaultTimeout = 10 * time.Minute

// DrainTimeout is how long Close waits for admitted calls before aborting.
const DrainTimeout = 5 * time.Second

// ReverseOptions configures the services a host offers to its plugin; it is
// plugin.ReverseOptions, so a host need not import the root package for it.
type ReverseOptions = plugin.ReverseOptions

// Command is how the C engine starts a package's process.
type Command struct {
	// Path is the executable, a regular file; a relative path is resolved
	// against the host's working directory.
	Path string
	// Args are the arguments after the executable name.
	Args []string
	// Dir is the working directory; empty is the package directory.
	Dir string
	// Env adds "KEY=value" entries to the scrubbed base environment (PATH,
	// plus SystemRoot on Windows); an entry named PATH replaces it. The host's
	// environment is never inherited.
	Env []string
	// StderrBytes bounds the retained stderr; zero retains 4096 bytes.
	StderrBytes int
}

// Options supplies the admission policy and launch choice.
type Options struct {
	// Verify runs after package verification and before process launch. Use it
	// to recheck caller-owned trust or a separately installed runtime package.
	Verify func(context.Context) error
	// Launch overrides how the package starts, for example to run source files
	// under a runtime the consumer manages (Path is that runtime, Args begin
	// with the script). When nil, the package's first entrypoint artifact is
	// started with no arguments. Dir defaults to the package directory, not the
	// caller's working directory: a plugin that runs commands for the user needs
	// Dir set explicitly.
	Launch *Command
	// Authorize runs before every call. When nil, any operation the reviewed
	// descriptor declares is allowed.
	Authorize func(context.Context, plugin.Request) error
	// Timeout bounds the handshake and calls without an earlier caller
	// deadline. Zero uses DefaultTimeout.
	Timeout time.Duration
	// Env adds KEY=value entries to the child's environment, which is otherwise
	// scrubbed (PATH only, plus SystemRoot on Windows). It applies to the default
	// launch and is added to Launch.Env when Launch is set. A name may appear only
	// once across both.
	Env []string
	// Reverse offers services to the plugin: calls from the plugin to this
	// host, limited to the operations its descriptor declares in Reverse. When
	// nil, every reverse call is denied.
	Reverse *ReverseOptions
	// Registry serves the plugin's reverse calls along the edges declared on it,
	// with forward calls to the processes registered there (see Registry).
	// Reverse must be set too: its Authorize runs first and its bounds apply, and
	// its Handle must be nil, since the registry is the handler.
	Registry *Registry
}

// Process is one plugin process behind a C engine session.
type Process struct {
	session *pledge.Session
}

// Open re-verifies the installed package, starts it and completes the
// handshake. Verification binds the launch to the installed content; it is not
// publisher trust, which stays with the consumer.
//
// ctx bounds the start and the handshake only. It does not bound the process:
// cancelling it after Open returns does not stop the plugin or its calls. Close
// ends the process, and each Call takes its own context.
func Open(ctx context.Context, installed store.Installed, options Options) (*Process, error) {
	var launch Command
	if options.Launch != nil {
		launch = *options.Launch
		if launch.Path == "" {
			return nil, fmt.Errorf("%w: launch path is required", plugin.ErrInvalid)
		}
	} else {
		path, err := installed.Executable()
		if err != nil {
			return nil, err
		}
		launch.Path = path
	}
	if launch.Dir == "" {
		launch.Dir = installed.Directory
	}
	env, err := withEnv(launch.Env, options.Env)
	if err != nil {
		return nil, err
	}
	launch.Env = env
	path, err := filepath.Abs(launch.Path)
	if err != nil {
		return nil, err
	}
	dir, err := filepath.Abs(launch.Dir)
	if err != nil {
		return nil, err
	}
	authorize := options.Authorize
	if authorize == nil {
		authorize = func(context.Context, plugin.Request) error { return nil }
	}
	timeout := options.Timeout
	if timeout == 0 {
		timeout = DefaultTimeout
	}
	var open func(context.Context, plugin.Descriptor, pledge.Launch, plugin.Options) (*pledge.Session, error)
	if options.Registry != nil {
		open = options.Registry.openProcess
	} else {
		lib, err := pledge.Default()
		if err != nil {
			return nil, err
		}
		open = lib.OpenProcess
	}
	session, err := open(ctx, installed.Manifest.Descriptor, pledge.Launch{
		Executable:  path,
		Arguments:   launch.Args,
		Environment: launch.Env,
		Directory:   dir,
		StderrBytes: launch.StderrBytes,
	}, plugin.Options{
		Verify: func(ctx context.Context, _ plugin.Descriptor) error {
			if err := installed.Verify(); err != nil {
				return err
			}
			if options.Verify != nil {
				return options.Verify(ctx)
			}
			return nil
		},
		Authorize: authorize,
		Timeout:   timeout,
		Reverse:   options.Reverse,
	})
	if err != nil {
		return nil, err
	}
	return &Process{session: session}, nil
}

// Done is closed once the plugin session has ended, whether by Close, an abort or
// a failed call. Anything whose lifetime is tied to the plugin, such as an
// endpoint grant (endpoint.Admit takes it), ends with it.
func (p *Process) Done() <-chan struct{} { return p.session.Done() }

// Descriptor is a copy of the session's reviewed descriptor.
func (p *Process) Descriptor() plugin.Descriptor { return p.session.Descriptor() }

// Call invokes "<contract>.<operation>" (see plugin.Descriptor.ResolveMethod).
// params is JSON-encoded, with nil meaning JSON null. A non-nil result receives
// the decoded payload; a null payload leaves it untouched.
func (p *Process) Call(ctx context.Context, method string, params any, result any) error {
	return p.CallProgress(ctx, method, params, result, nil)
}

// CallProgress is Call for an operation that declares progress: onProgress
// receives its progress and log events while the call runs. It must not block.
// Events beyond the rate limit are dropped and counted in the next event's
// Dropped field. The result is unchanged.
func (p *Process) CallProgress(ctx context.Context, method string, params any, result any, onProgress func(plugin.Progress), options ...plugin.CallOptions) error {
	ref, operation, err := p.session.Descriptor().ResolveMethod(method)
	if err != nil {
		return err
	}
	payload := json.RawMessage("null")
	if params != nil {
		encoded, err := json.Marshal(params)
		if err != nil {
			return err
		}
		payload = encoded
	}
	raw, err := p.session.CallProgress(ctx, ref, operation, payload, onProgress, options...)
	if err != nil {
		return err
	}
	if result == nil || len(raw) == 0 || string(raw) == "null" {
		return nil
	}
	return json.Unmarshal(raw, result)
}

// Stderr returns bounded, untrusted diagnostic output from the child.
func (p *Process) Stderr() string { return p.session.Stderr() }

// Close drains admitted calls for DrainTimeout, then aborts the child.
func (p *Process) Close() error {
	ctx, cancel := context.WithTimeout(context.Background(), DrainTimeout)
	defer cancel()
	err := p.session.Close(ctx)
	if err != nil && !errors.Is(err, plugin.ErrClosed) {
		_ = p.session.Abort()
	}
	return err
}

// withEnv returns the launch environment with extra entries added. Both lists
// are KEY=value entries; a name may appear only once across them, so what the
// child sees never depends on an order or on a platform's duplicate rule.
func withEnv(launch, extra []string) ([]string, error) {
	if len(extra) == 0 {
		return launch, nil
	}
	merged := append(append([]string(nil), launch...), extra...)
	seen := map[string]bool{}
	for _, entry := range merged {
		key, _, ok := strings.Cut(entry, "=")
		if !ok || key == "" || strings.ContainsRune(entry, 0) || seen[key] {
			return nil, fmt.Errorf("%w: environment entries must be KEY=value with distinct names", plugin.ErrInvalid)
		}
		seen[key] = true
	}
	return merged, nil
}
