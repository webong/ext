package processgraph

import (
	"context"
	"errors"
	"os"
	"os/exec"
	"sync"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

// Pipe is a duplex byte transport for a C-owned process. Close stops and joins
// the process before returning. The caller closes the graph after the pipe.
type Pipe struct {
	read, write *os.File
	process     *Process
	done        chan struct{}
	once        sync.Once
	err         error
}

// StartPipe uses cmd's remaining launch fields and replaces stdin/stdout with
// private pipes. It observes natural exit even if descendants retain stdout.
func StartPipe(graph *library.Object, cmd *exec.Cmd) (*Pipe, error) {
	if cmd == nil {
		return nil, errors.New("command required")
	}
	read, out, err := os.Pipe()
	if err != nil {
		return nil, err
	}
	in, write, err := os.Pipe()
	if err != nil {
		read.Close()
		out.Close()
		return nil, err
	}
	command := *cmd
	command.Stdin, command.Stdout = in, out
	process, err := Start(graph, &command)
	in.Close()
	out.Close()
	if err != nil {
		read.Close()
		write.Close()
		return nil, err
	}
	p := &Pipe{read: read, write: write, process: process, done: make(chan struct{})}
	go func() { defer close(p.done); _ = process.Wait(context.Background()) }()
	return p, nil
}
func (p *Pipe) Read(b []byte) (int, error)  { return p.read.Read(b) }
func (p *Pipe) Write(b []byte) (int, error) { return p.write.Write(b) }
func (p *Pipe) Close() error {
	p.once.Do(func() {
		p.read.Close()
		p.write.Close()
		p.err = p.process.Close()
		<-p.done
	})
	return p.err
}
