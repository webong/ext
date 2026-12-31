package model_test

import (
	"context"
	"errors"
	cpledge "github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"runtime"
	"testing"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/author"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/inprocess"
	domain "github.com/webong/ext/src/ctn/contract/model"
	"github.com/webong/ext/src/ctn/internal/contracttest"
	bridge "github.com/webong/ext/src/ctn/model"
)

type unavailableProvider struct{}

func (unavailableProvider) Name() string           { return "example" }
func (unavailableProvider) Capabilities() []string { return nil }
func (unavailableProvider) Load(context.Context, *domain.InstalledModel) (domain.Session, error) {
	return nil, domain.ErrUnavailable
}

func TestTensorContractRejectsInvalidInput(t *testing.T) {
	ctx := context.Background()
	auth := func(context.Context, plugin.Request) error { return nil }
	r, err := author.New(plugin.Identity{ID: "example", Revision: "r1", Version: "1"})
	if err != nil {
		t.Fatal(err)
	}
	d, err := bridge.RegisterProvider(r, unavailableProvider{}, auth)
	if err != nil {
		t.Fatal(err)
	}
	g, err := r.Guest(author.Options{Authorize: auth})
	if err != nil {
		t.Fatal(err)
	}
	b, err := inprocess.New(g)
	if err != nil {
		t.Fatal(err)
	}
	s, err := openC(ctx, *d, plugin.Options{
		Verify:    func(context.Context, plugin.Descriptor) error { return nil },
		Connect:   func(context.Context, plugin.Descriptor) (plugin.Backend, error) { return b, nil },
		Authorize: auth,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close(ctx)
	c := bridge.NewClient(s)
	_, err = c.Infer(ctx, bridge.InferRequest{Root: "/tmp", Reference: "example/m@v1"})
	if !errors.Is(err, domain.ErrInvalid) {
		t.Fatalf("empty tensors accepted: %v", err)
	}
}

func TestContractFixtures(t *testing.T) {
	var operations []string
	for _, operation := range bridge.Descriptor(plugin.Identity{}).Contracts[0].Operations {
		operations = append(operations, operation.Name)
	}
	dir := contracttest.Dir(t, "intelligence", "tensor", "v1")
	contracttest.Check(t, dir, bridge.Protocol, operations, map[string]contracttest.Type{
		"Tensor": contracttest.Of[domain.Tensor](),
		"InferRequest": contracttest.With(func(r bridge.InferRequest) error {
			// The cases use POSIX roots. A host checks roots in its own path
			// convention, and "/models" has no drive letter on Windows.
			if runtime.GOOS == "windows" && r.Root == "/models" {
				r.Root = `C:\models`
			}
			return r.Validate()
		}),
		"InferResponse": contracttest.Of[bridge.InferResponse](),
	})
}

// openC opens a session through the C engine.
func openC(ctx context.Context, d plugin.Descriptor, o plugin.Options) (*cpledge.Session, error) {
	lib, err := cpledge.Default()
	if err != nil {
		return nil, err
	}
	return lib.Open(ctx, d, o)
}
