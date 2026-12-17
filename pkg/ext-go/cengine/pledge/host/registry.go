package host

import (
	"context"
	"sync"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
)

// ErrExists is returned by a Registry for a contract that is already
// registered, or a reverse operation that is already routed.
var ErrExists = pledge.ErrRegistryExists

// Registry composes plugins through their host: a reverse call one plugin makes
// is served by a forward call to another plugin, along an edge the host
// declared with Route. It is the C engine's registry object on the engine this program binds
// (pledge.Default), and it answers lib/pledge/testdata/v1/registry-cases.json, which documents
// the rules, the refusal codes and how cycles are refused.
//
// A process is a source when it is opened with Options.Registry, and a target
// once Register names the contract it serves. The contract is unregistered when
// the target's session ends. A Registry is safe for concurrent use.
type Registry struct {
	once sync.Once
	r    *pledge.Registry
	err  error
}

// NewRegistry returns an empty registry. The engine's registry is made on first use.
func NewRegistry() *Registry { return &Registry{} }

func (r *Registry) init() error {
	r.once.Do(func() {
		var lib *pledge.Library
		if lib, r.err = pledge.Default(); r.err == nil {
			r.r, r.err = lib.NewRegistry()
		}
	})
	return r.err
}

func (r *Registry) openProcess(ctx context.Context, d plugin.Descriptor, launch pledge.Launch, options plugin.Options) (*pledge.Session, error) {
	if err := r.init(); err != nil {
		return nil, err
	}
	return r.r.OpenProcess(ctx, d, launch, options)
}

// Register names p as the process that serves contract. p's descriptor must
// list the contract (ErrUnsupported otherwise); ErrExists when the contract is
// already registered. The contract is unregistered when p's session ends.
func (r *Registry) Register(contract plugin.ContractRef, p *Process) error {
	if p == nil {
		return plugin.ErrInvalid
	}
	if err := r.init(); err != nil {
		return err
	}
	return r.r.Register(contract, p.session)
}

// Unregister removes contract and waits for the forward calls routed to its
// process to return. ErrNotFound when it is not registered.
func (r *Registry) Unregister(contract plugin.ContractRef) error {
	if err := r.init(); err != nil {
		return err
	}
	return r.r.Unregister(contract)
}

// Route declares one edge: a reverse call of fromOperation in from is served by
// a call of toOperation in to. ErrExists when that reverse operation is already
// routed.
func (r *Registry) Route(from plugin.ContractRef, fromOperation string, to plugin.ContractRef, toOperation string) error {
	if err := r.init(); err != nil {
		return err
	}
	return r.r.Route(from, fromOperation, to, toOperation)
}
