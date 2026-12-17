// Package nativeprocess adapts CTX's launch choices to C-owned process nodes.
package nativeprocess

import (
	"context"
	"fmt"
	"os/exec"
	"sync"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	engine "github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/processgraph"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
)

func Open() (*library.Object, error) {
	lib, err := engine.Default()
	if err != nil {
		return nil, fmt.Errorf("CTX execution: %w", err)
	}
	return lib.Objects().Open("execution_graph", map[string]any{"mode": "commands"}, nil)
}
func Run(ctx context.Context, cmd *exec.Cmd) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	graph, err := Open()
	if err != nil {
		return err
	}
	defer graph.Close()
	return processgraph.Run(ctx, graph, cmd)
}

type transport struct {
	*processgraph.Pipe
	graph *library.Object
	once  sync.Once
	err   error
}

func (t *transport) Close() error {
	t.once.Do(func() {
		t.err = t.Pipe.Close()
		if err := t.graph.Close(); t.err == nil {
			t.err = err
		}
	})
	return t.err
}
func Connect(ctx context.Context, cmd *exec.Cmd) (pledge.Backend, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	graph, err := Open()
	if err != nil {
		return nil, err
	}
	pipe, err := processgraph.StartPipe(graph, cmd)
	if err != nil {
		graph.Close()
		return nil, err
	}
	conn := &transport{Pipe: pipe, graph: graph}
	if err := ctx.Err(); err != nil {
		conn.Close()
		return nil, err
	}
	return jsonline.NewClient(conn), nil
}
