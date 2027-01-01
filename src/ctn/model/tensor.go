// Package model bridges src/ctn/contract/model tensor providers to the Ext plugin contract.
// The wire contract is language-neutral; this package supplies Go host and
// guest helpers. A host still chooses and trusts a sealed provider package.
package model

import (
	"context"
	"encoding/json"
	"fmt"
	"path/filepath"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/author"
	domain "github.com/webong/ext/src/ctn/contract/model"
	"github.com/webong/ext/src/ctn/internal/envelope"
)

const ContractName = "ext.intelligence.tensor"
const ContractVersion = "v1"
const Protocol = ContractName + "/" + ContractVersion
const MaxWireTensorBytes = 16 << 20

var ContractRef = plugin.ContractRef{Name: ContractName, Version: ContractVersion}

type InferRequest struct {
	Root      string          `json:"root"`
	Reference string          `json:"reference"`
	Inputs    []domain.Tensor `json:"inputs"`
	// Device is cpu, gpu, npu or neuralEngine, or empty for the provider's default.
	Device string `json:"device,omitempty"`
}

type InferResponse struct {
	Outputs []domain.Tensor `json:"outputs"`
}

func (r InferRequest) Validate() error {
	if r.Root == "" || !filepath.IsAbs(r.Root) {
		return fmt.Errorf("%w: an absolute model root is required", domain.ErrInvalid)
	}
	if _, err := domain.ReferenceFrom(r.Reference); err != nil {
		return err
	}
	switch r.Device {
	case "", "cpu", "gpu", "npu", "neuralEngine":
	default:
		return fmt.Errorf("%w: unknown device %q", domain.ErrInvalid, r.Device)
	}
	if len(r.Inputs) == 0 || len(r.Inputs) > 64 {
		return fmt.Errorf("%w: expected 1 to 64 input tensors", domain.ErrInvalid)
	}
	total := 0
	for _, input := range r.Inputs {
		if err := input.Validate(); err != nil {
			return err
		}
		if len(input.Data) > MaxWireTensorBytes-total {
			return fmt.Errorf("%w: input tensors exceed the wire limit", domain.ErrInvalid)
		}
		total += len(input.Data)
	}
	return nil
}

func (r InferResponse) Validate() error {
	if len(r.Outputs) == 0 || len(r.Outputs) > 64 {
		return fmt.Errorf("%w: expected 1 to 64 output tensors", domain.ErrInvalid)
	}
	total := 0
	for _, output := range r.Outputs {
		if err := output.Validate(); err != nil {
			return err
		}
		if len(output.Data) > MaxWireTensorBytes-total {
			return fmt.Errorf("%w: output tensors exceed the wire limit", domain.ErrInvalid)
		}
		total += len(output.Data)
	}
	return nil
}

func inferMethod() author.Method[InferRequest, InferResponse] {
	return author.Method[InferRequest, InferResponse]{
		Contract:       ContractRef,
		Operation:      plugin.Operation{Name: "infer", Surface: "action"},
		ValidateInput:  InferRequest.Validate,
		ValidateOutput: InferResponse.Validate,
	}
}

// ProcessCaller calls a dotted method on an already authorized Ext process.
// The process returned by the Ext host package implements this interface.
type ProcessCaller interface {
	Call(context.Context, string, any, any) error
}

type processCaller struct{ process ProcessCaller }

func (p processCaller) Call(ctx context.Context, contract plugin.ContractRef, operation string, data json.RawMessage) (json.RawMessage, error) {
	var response json.RawMessage
	err := p.process.Call(ctx, contract.Name+"."+operation, data, &response)
	return response, err
}

// Client calls a ext.intelligence.tensor/v1 guest through an already authorized session.
type Client struct{ caller author.Caller }

func NewClient(caller author.Caller) *Client { return &Client{caller: caller} }

// NewProcessClient wraps a running package opened by an Ext host. The caller
// owns the process lifetime, package trust and authorization.
func NewProcessClient(process ProcessCaller) *Client {
	if process == nil {
		return NewClient(nil)
	}
	return NewClient(processCaller{process: process})
}

func (c *Client) Infer(ctx context.Context, request InferRequest) (InferResponse, error) {
	if err := request.Validate(); err != nil {
		return InferResponse{}, err
	}
	return envelope.Call(ctx, c.caller, envelope.NewClaim(), inferMethod(), request)
}

// RegisterProvider serves a selected native provider. The guest reopens and
// verifies the model bundle on every call, and closes the native session.
// The authorize callback must enforce guest-side access policy.
func RegisterProvider(registry *author.Registry, provider domain.Provider, authorize func(context.Context, plugin.Request) error) (*plugin.Descriptor, error) {
	if registry == nil || provider == nil || authorize == nil {
		return nil, plugin.ErrInvalid
	}
	err := envelope.Register(registry, inferMethod(), func(ctx context.Context, request InferRequest) (InferResponse, error) {
		ref, err := domain.ReferenceFrom(request.Reference)
		if err != nil {
			return InferResponse{}, err
		}
		if ref.Provider != provider.Name() {
			return InferResponse{}, fmt.Errorf("%w: model provider does not match guest", domain.ErrInvalid)
		}
		if request.Device != "" {
			return InferResponse{}, fmt.Errorf("%w: this provider can't choose a device", domain.ErrInvalid)
		}
		store, err := domain.OpenStore(request.Root)
		if err != nil {
			return InferResponse{}, err
		}
		defer store.Close()
		model, err := store.Resolve(ctx, ref.Provider, ref.Name, ref.Version)
		if err != nil {
			return InferResponse{}, err
		}
		session, err := provider.Load(ctx, model)
		if err != nil {
			return InferResponse{}, err
		}
		defer session.Close()
		outputs, err := session.Infer(ctx, request.Inputs)
		return InferResponse{Outputs: outputs}, err
	})
	if err != nil {
		return nil, err
	}
	descriptor := registry.Descriptor()
	return &descriptor, nil
}
