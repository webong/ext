package inference

import (
	"context"
	"errors"
	"testing"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/author"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/inprocess"
	"github.com/webong/ext/src/ctn/contract/inference"
)

// bareProvider implements no operation, and its credentials are refused.
type bareProvider struct{}

func (bareProvider) Info(context.Context) (inference.ProviderInfo, error) {
	return inference.ProviderInfo{}, inference.ErrAuthentication
}
func (bareProvider) Close() error { return nil }

func TestProviderFailuresKeepTheirCategory(t *testing.T) {
	ctx := t.Context()
	allow := func(context.Context, plugin.Request) error { return nil }
	registry, err := author.New(plugin.Identity{ID: "bare", Revision: "r1", Version: "1"})
	if err != nil {
		t.Fatal(err)
	}
	descriptor, err := RegisterProvider(registry, bareProvider{}, allow)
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
	defer session.Close(ctx)
	client := NewClient(session)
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
