// Package nativeprocess adapts CTX's launch choices to C-owned process nodes.
package nativeprocess

import (
	"context"
	"fmt"
	"os"
	"os/exec"
	"sync"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	plugin "github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
	"github.com/webong/ext/pkg/ext-go/cgoengine/plugin/host/processgraph"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
)

func Open() (*library.Object, error) {
	var native *library.Library
	var err error
	if path := os.Getenv("EXT_PLUGIN_LIBRARY"); path != "" {
		native, err = library.Open(path)
	} else if _, ok := library.Provided("ext_plugin"); ok {
		native, err = library.OpenProvided("ext_plugin", "")
	} else {
		return nil, fmt.Errorf("CTX execution requires EXT_PLUGIN_LIBRARY or a provided ext_plugin library")
	}
	if err != nil {
		return nil, err
	}
	api, err := library.BindInterface(native, "ext_plugin", 1)
	if err != nil {
		return nil, err
	}
	lib, err := library.Describe(api)
	if err != nil {
		return nil, err
	}
	return lib.Open("execution_graph", map[string]any{"mode": "commands"}, nil)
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
func Connect(ctx context.Context, cmd *exec.Cmd) (plugin.Backend, error) {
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
