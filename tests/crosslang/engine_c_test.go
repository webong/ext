//go:build ext_pledge_cgo && cgo && (darwin || linux)

package crosslang_test

import (
	"context"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	_ "github.com/webong/ext/pkg/ext-go/cgoengine/pledge/linked" // the engine's cgo driver
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/plugintest"
)

func cEngine(t *testing.T) *pledge.Library {
	t.Helper()
	lib, err := pledge.Default()
	if err != nil {
		t.Fatal(err)
	}
	return lib
}

// runFrames runs the frames suite on a guest through the Go test session and through the C engine
// (over its cgo driver), over the backend the factory makes and, for a guest that is a process
// (path is not empty), with the engine owning that process.
func runFrames(t *testing.T, factory plugintest.Factory, path string, opts plugintest.FramesOptions) {
	t.Run("Go session", func(t *testing.T) { plugintest.RunFrames(t, factory, opts) })
	t.Run("C engine, Go client", func(t *testing.T) {
		lib := cEngine(t)
		plugintest.RunFramesWithHost(t, factory, func(ctx context.Context, d plugin.Descriptor, o plugin.Options) (plugintest.FramesHost, error) {
			return lib.Open(ctx, d, o)
		}, opts)
	})
	if path == "" {
		return
	}
	t.Run("C engine, engine-owned process", func(t *testing.T) {
		lib := cEngine(t)
		plugintest.RunFramesWithHost(t, factory, func(ctx context.Context, d plugin.Descriptor, o plugin.Options) (plugintest.FramesHost, error) {
			return lib.OpenProcess(ctx, d, pledge.Launch{Executable: path}, o)
		}, opts)
	})
}

func runGuestConformance(t *testing.T, factory plugintest.Factory) {
	lib := cEngine(t)
	plugintest.RunWithHost(t, factory, func(ctx context.Context, d plugin.Descriptor, o plugin.Options) (plugintest.Host, error) {
		return lib.Open(ctx, d, o)
	})
}
