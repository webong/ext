package main

import (
	"context"
	"os"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/src/ctn/contract/inference"
	bridge "github.com/webong/ext/src/ctn/inference"
)

type fixture struct{}

// Info reports EXT_TEST_INFERENCE_NAME as the name, so a test can see that
// the caller's environment reaches the provider.
func (fixture) Info(context.Context) (inference.ProviderInfo, error) {
	return inference.ProviderInfo{ID: "inference-fixture", Name: os.Getenv("EXT_TEST_INFERENCE_NAME")}, nil
}
func (fixture) Close() error { return nil }

func main() {
	err := bridge.ServeCurrentExecutable(context.Background(), "inference-fixture", "1.0.0", fixture{}, func(context.Context, plugin.Request) error { return nil })
	if err != nil {
		os.Exit(1)
	}
}
