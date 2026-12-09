package bridgecmd

import (
	"context"
	"fmt"
	"io"
	"os"
	"os/exec"
	"sync"
	"time"

	"github.com/hashicorp/go-hclog"
	hc "github.com/hashicorp/go-plugin"
	"github.com/hashicorp/go-plugin/runner"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cgoengine/plugin/host/processgraph"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/hashicorp"
)

// go-plugin still negotiates its transport and mTLS. Its runner delegates every
// process operation to C, so transport choice cannot create a second lifecycle.
func connectNativeHashicorp(ctx context.Context, selection hashicorp.Process) (plugin.Backend, error) {
	if err := selection.Verify(); err != nil {
		return nil, err
	}
	timeout := plugin.DefaultTimeout
	if deadline, ok := ctx.Deadline(); ok && time.Until(deadline) < timeout {
		timeout = time.Until(deadline)
	}
	client := hc.NewClient(&hc.ClientConfig{HandshakeConfig: hashicorp.HandshakeConfig(), Plugins: hc.PluginSet{hashicorp.PluginName: &hashicorp.Plugin{}}, AllowedProtocols: []hc.Protocol{hc.Protocol(selection.Protocol)}, SkipHostEnv: true, AutoMTLS: true, StartTimeout: timeout, Logger: hclog.NewNullLogger(), RunnerFunc: func(_ hclog.Logger, metadata *exec.Cmd, _ string) (runner.Runner, error) {
		cmd := exec.Command(selection.Executable, selection.Arguments...)
		cmd.Env = append(append([]string{}, selection.Environment...), metadata.Env...)
		cmd.Stdin = metadata.Stdin
		return newNativeRunner(cmd)
	}})
	return hashicorp.Connect(ctx, client)
}

type nativeRunner struct {
	command                     *exec.Cmd
	graph                       *library.Object
	process                     *processgraph.Process
	stdout, stderr, out, errout *os.File
	done                        chan struct{}
	waitErr                     error
	once                        sync.Once
	id                          string
}

func newNativeRunner(cmd *exec.Cmd) (*nativeRunner, error) {
	g, e := openProcessGraph()
	if e != nil {
		return nil, e
	}
	r, w, e := os.Pipe()
	if e != nil {
		g.Close()
		return nil, e
	}
	er, ew, e := os.Pipe()
	if e != nil {
		r.Close()
		w.Close()
		g.Close()
		return nil, e
	}
	cmd.Stdout, cmd.Stderr = w, ew
	return &nativeRunner{command: cmd, graph: g, stdout: r, stderr: er, out: w, errout: ew, done: make(chan struct{})}, nil
}
func (r *nativeRunner) Start(ctx context.Context) error {
	if e := ctx.Err(); e != nil {
		r.cleanup()
		return e
	}
	p, e := processgraph.Start(r.graph, r.command)
	r.out.Close()
	r.errout.Close()
	if e != nil {
		r.cleanup()
		return e
	}
	r.process = p
	id, e := p.PID()
	if e != nil {
		p.Close()
		r.cleanup()
		return e
	}
	r.id = fmt.Sprint(id)
	go func() { r.waitErr = p.Wait(context.Background()); r.graph.Close(); close(r.done) }()
	return nil
}
func (r *nativeRunner) Wait(ctx context.Context) error {
	select {
	case <-r.done:
		return r.waitErr
	case <-ctx.Done():
		return ctx.Err()
	}
}
func (r *nativeRunner) cleanup() {
	r.once.Do(func() { r.graph.Close(); r.out.Close(); r.errout.Close(); r.stdout.Close(); r.stderr.Close() })
}
func (r *nativeRunner) Kill(context.Context) error {
	if r.process != nil {
		r.process.Close()
		<-r.done
	}
	r.cleanup()
	return nil
}
func (r *nativeRunner) ID() string   { return r.id }
func (r *nativeRunner) Name() string { return r.command.Path }
func (r *nativeRunner) Diagnose(context.Context) string {
	return "native execution graph command failed"
}
func (r *nativeRunner) Stdout() io.ReadCloser                            { return eofReader{r.stdout} }
func (r *nativeRunner) Stderr() io.ReadCloser                            { return eofReader{r.stderr} }
func (r *nativeRunner) PluginToHost(n, a string) (string, string, error) { return n, a, nil }
func (r *nativeRunner) HostToPlugin(n, a string) (string, string, error) { return n, a, nil }

// go-plugin drains these streams but does not own their file descriptors.
type eofReader struct{ *os.File }

func (r eofReader) Read(b []byte) (int, error) {
	n, e := r.File.Read(b)
	if e != nil {
		r.File.Close()
	}
	return n, e
}
