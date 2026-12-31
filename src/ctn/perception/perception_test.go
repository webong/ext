package perception_test

import (
	"context"
	cpledge "github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"testing"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/author"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/inprocess"
	domain "github.com/webong/ext/src/ctn/contract/perception"
	"github.com/webong/ext/src/ctn/internal/contracttest"
	bridge "github.com/webong/ext/src/ctn/perception"
)

type fixtureProvider struct{}

func (fixtureProvider) Info(context.Context) (domain.Info, error) {
	return domain.Info{ID: "fixture", Capabilities: []string{"image.observe", "text.interpret"}}, nil
}

func TestContractFixtures(t *testing.T) {
	// A response is checked against its request, so these take the widest one.
	parts := make([]domain.Part, 16)
	for i := range parts {
		parts[i] = domain.Part{Kind: "text", Text: "a"}
	}
	contracttest.Check(t, contracttest.Dir(t, "intelligence", "perception", "v1"),
		bridge.Protocol, bridge.Descriptor(plugin.Identity{}).Contracts[0].Operations,
		map[string]contracttest.Type{
			"Empty":            contracttest.Of[struct{}](),
			"Info":             contracttest.Of[domain.Info](),
			"Part":             contracttest.Of[domain.Part](),
			"InterpretRequest": contracttest.Of[domain.InterpretRequest](),
			"Finding":          contracttest.Of[domain.Finding](),
			"InterpretResponse": contracttest.With(func(r domain.InterpretResponse) error {
				return r.Validate(domain.InterpretRequest{RequestID: r.RequestID, Model: "m", Parts: parts})
			}),
			"Region":         contracttest.Of[domain.Region](),
			"Observation":    contracttest.Of[domain.Observation](),
			"ObserveRequest": contracttest.Of[domain.ObserveRequest](),
			"ObserveResponse": contracttest.With(func(r domain.ObserveResponse) error {
				return r.Validate(domain.ObserveRequest{RequestID: r.RequestID, Model: "m", MediaType: "image/png", Image: []byte{1}})
			}),
		})
}
func (fixtureProvider) Close() error { return nil }
func (fixtureProvider) Observe(_ context.Context, request domain.ObserveRequest) (domain.ObserveResponse, error) {
	return domain.ObserveResponse{RequestID: request.RequestID, Observations: []domain.Observation{{Kind: "object", Label: "cat", Confidence: 0.9, Region: domain.Region{Width: 2, Height: 2}}}}, nil
}
func (fixtureProvider) Interpret(_ context.Context, request domain.InterpretRequest) (domain.InterpretResponse, error) {
	return domain.InterpretResponse{RequestID: request.RequestID, Findings: []domain.Finding{{Kind: "summary", Text: "hello", SourceParts: []int{0}}}}, nil
}

func TestHostGuestRoundTrip(t *testing.T) {
	ctx := context.Background()
	authorize := func(context.Context, plugin.Request) error { return nil }
	registry, err := author.New(plugin.Identity{ID: "fixture", Revision: "r1", Version: "1"})
	if err != nil {
		t.Fatal(err)
	}
	descriptor, err := bridge.RegisterProvider(registry, fixtureProvider{}, authorize)
	if err != nil {
		t.Fatal(err)
	}
	guest, err := registry.Guest(author.Options{Authorize: authorize})
	if err != nil {
		t.Fatal(err)
	}
	backend, err := inprocess.New(guest)
	if err != nil {
		t.Fatal(err)
	}
	session, err := openC(ctx, *descriptor, plugin.Options{
		Verify:    func(context.Context, plugin.Descriptor) error { return nil },
		Authorize: authorize,
		Connect:   func(context.Context, plugin.Descriptor) (plugin.Backend, error) { return backend, nil },
	})
	if err != nil {
		t.Fatal(err)
	}
	defer session.Close(ctx)
	client := bridge.NewClient(session)
	request := domain.InterpretRequest{RequestID: "r1", Model: "m", Parts: []domain.Part{{Kind: "text", Text: "hello"}}}
	response, err := client.Interpret(ctx, request)
	if err != nil || len(response.Findings) != 1 || response.Findings[0].SourceParts[0] != 0 {
		t.Fatalf("interpretation round trip: %+v, %v", response, err)
	}
	observation, err := client.Observe(ctx, domain.ObserveRequest{RequestID: "r2", Model: "m", MediaType: "image/png", Image: []byte{1}})
	if err != nil || len(observation.Observations) != 1 || observation.Observations[0].Label != "cat" {
		t.Fatalf("observation round trip: %+v, %v", observation, err)
	}
}

// openC opens a session through the C engine.
func openC(ctx context.Context, d plugin.Descriptor, o plugin.Options) (*cpledge.Session, error) {
	lib, err := cpledge.Default()
	if err != nil {
		return nil, err
	}
	return lib.Open(ctx, d, o)
}
