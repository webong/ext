package inference

import (
	"context"
	"errors"
	"testing"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/author"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/inprocess"
	"github.com/webong/ext/src/ctn/contract/inference"
	"github.com/webong/ext/src/ctn/internal/contracttest"
)

// bareProvider implements no operation, and its credentials are refused.
type bareProvider struct{}

func (bareProvider) Info(context.Context) (inference.ProviderInfo, error) {
	return inference.ProviderInfo{}, inference.ErrAuthentication
}
func (bareProvider) Close() error { return nil }

// openProvider serves the provider in process and returns a client of it.
func openProvider(t *testing.T, provider inference.Provider) *Client {
	t.Helper()
	ctx := t.Context()
	allow := func(context.Context, plugin.Request) error { return nil }
	registry, err := author.New(plugin.Identity{ID: "bare", Revision: "r1", Version: "1"})
	if err != nil {
		t.Fatal(err)
	}
	descriptor, err := RegisterProvider(registry, provider, allow)
	if err != nil {
		t.Fatal(err)
	}
	guest, err := registry.Guest(author.Options{Authorize: allow})
	if err != nil {
		t.Fatal(err)
	}
	backend, err := inprocess.New(guest)
	if err != nil {
		t.Fatal(err)
	}
	session, err := Open(ctx, *descriptor, plugin.Options{
		Verify:    func(context.Context, plugin.Descriptor) error { return nil },
		Connect:   func(context.Context, plugin.Descriptor) (plugin.Backend, error) { return backend, nil },
		Authorize: allow,
	})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = session.Close(context.Background()) })
	return NewClient(session)
}

func TestProviderFailuresKeepTheirCategory(t *testing.T) {
	ctx := t.Context()
	client := openProvider(t, bareProvider{})
	generation := inference.GenerationRequest{Model: "m"}
	for name, test := range map[string]struct {
		call func() error
		want error
	}{
		"capabilities": {func() error { _, err := client.Capabilities(ctx); return err }, inference.ErrAuthentication},
		"health":       {func() error { _, err := client.Health(ctx); return err }, inference.ErrAuthentication},
		"generate":     {func() error { _, err := client.Generate(ctx, generation); return err }, inference.ErrUnsupported},
		"stream":       {func() error { _, err := client.Stream(ctx, generation); return err }, inference.ErrUnsupported},
		"embed":        {func() error { _, err := client.Embed(ctx, inference.EmbeddingRequest{}); return err }, inference.ErrUnsupported},
		"transcribe":   {func() error { _, err := client.Transcribe(ctx, inference.TranscriptionRequest{}); return err }, inference.ErrUnsupported},
		"synthesize":   {func() error { _, err := client.Synthesize(ctx, inference.SpeechRequest{}); return err }, inference.ErrUnsupported},
		"models":       {func() error { _, err := client.Models(ctx); return err }, inference.ErrUnsupported},
	} {
		if err := test.call(); !errors.Is(err, test.want) {
			t.Errorf("%s: %v, want %v", name, err, test.want)
		}
	}
}

// failingProvider fails every generation with err.
type failingProvider struct {
	bareProvider
	err error
}

func (p failingProvider) Generate(context.Context, inference.GenerationRequest) (inference.GenerationResponse, error) {
	return inference.GenerationResponse{}, p.err
}

// The engine replaces a code it does not accept with operation_failed, so every
// code of the contract has to make the trip.
func TestEveryContractErrorReachesTheHost(t *testing.T) {
	for _, code := range contracttest.Errors(t, contracttest.Dir(t, "intelligence", "inference", "v1")) {
		category := inference.Category(code)
		if code != "invalid_response" && category == inference.ErrInvalidResponse {
			t.Errorf("ctn has no category for %q", code)
		}
		_, err := openProvider(t, failingProvider{err: category}).Generate(t.Context(), inference.GenerationRequest{Model: "m"})
		var remote *inference.RemoteError
		if !errors.As(err, &remote) || remote.Code != code || !errors.Is(err, category) {
			t.Errorf("%s: %v", code, err)
		}
	}
}
