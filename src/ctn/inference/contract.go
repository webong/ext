// Package inference bridges the portable src/ctn/contract/inference contract with the Ext
// plugin engine. It declares the ext.intelligence.inference/v1 plugin contract and
// supplies host and guest helpers so any src/ctn/contract/inference Provider can be served
// as an Ext plugin guest and invoked by a host through a plugin session.
//
// The package depends only on src/ctn/contract/inference (the contract) and
// pkg/ext-go/engine/plugin (the plugin mechanics). It knows nothing about CTN command
// dispatch or any concrete provider.
package inference

import (
	"context"
	native "github.com/webong/ext/pkg/ext-go/cengine/pledge"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/stream"
	"github.com/webong/ext/src/ctn/contract/inference"
)

// ContractName is the recorded plugin contract name (see docs/contract-names.md).
const ContractName = "ext.intelligence.inference"

// ContractVersion is the contract version.
const ContractVersion = "v1"

// Protocol is the contract and version a provider's entrypoint speaks.
const Protocol = ContractName + "/" + ContractVersion

// ContractRef is the exact contract reference for ext.intelligence.inference/v1.
var ContractRef = plugin.ContractRef{Name: ContractName, Version: ContractVersion}

// Host and guest construction types are re-exported here so inference programs
// depend on the integration module instead of importing the engine directly.
type Identity = plugin.Identity
type DescriptorType = plugin.Descriptor
type Session = native.Session
type Options = plugin.Options
type Request = plugin.Request
type Backend = plugin.Backend
type Launch = native.Launch

// Open opens a session over the backend opts.Connect supplies.
func Open(ctx context.Context, d plugin.Descriptor, opts plugin.Options) (*Session, error) {
	lib, err := native.Default()
	if err != nil {
		return nil, err
	}
	return lib.Open(ctx, d, opts)
}

// OpenProcess opens a session to a provider executable the C engine launches
// itself: launch.Executable must be absolute, and its environment is scrubbed to
// PATH plus launch.Environment. opts.Connect is not used.
func OpenProcess(ctx context.Context, d plugin.Descriptor, launch Launch, opts plugin.Options) (*Session, error) {
	lib, err := native.Default()
	if err != nil {
		return nil, err
	}
	return lib.OpenProcess(ctx, d, launch, opts)
}

// Operation names for the ext.intelligence.inference/v1 contract. Surfaces are
// admission classifications with no built-in authority.
const (
	OpCapabilities = "capabilities" // observation
	OpHealth       = "health"       // observation
	OpGenerate     = "generate"     // action
	OpStream       = "stream"       // action (opens an ext.stream of GenerationEvent)
	OpEmbed        = "embed"        // action
	OpTranscribe   = "transcribe"   // action
	OpSynthesize   = "synthesize"   // action (opens an ext.stream of audio bytes)
	OpModels       = "models"       // observation
	OpClose        = "close"        // action
)

// Operations returns the full declared operation set for the contract, with
// surfaces. Stream and synthesize declare progress because they may emit
// stream frames before completion.
func Operations() []plugin.Operation {
	return []plugin.Operation{
		{Name: OpCapabilities, Surface: "observation"},
		{Name: OpHealth, Surface: "observation"},
		{Name: OpGenerate, Surface: "action"},
		{Name: OpStream, Surface: "action", Progress: true},
		{Name: OpEmbed, Surface: "action"},
		{Name: OpTranscribe, Surface: "action"},
		{Name: OpSynthesize, Surface: "action", Progress: true},
		{Name: OpModels, Surface: "observation"},
		{Name: OpClose, Surface: "action"},
	}
}

// Descriptor builds the plugin Descriptor for an inference provider plugin
// given its identity. The provider advertises exactly the operations it
// supports through src/ctn/contract/inference.ProviderInfo.Capabilities; the descriptor
// declares the complete contract surface and the guest enforces support at
// call time.
func Descriptor(id plugin.Identity) plugin.Descriptor {
	return plugin.Descriptor{
		APIVersion: plugin.APIVersion,
		Identity:   id,
		Contracts: []plugin.Contract{
			{ContractRef: ContractRef, Operations: Operations()},
			{ContractRef: stream.Contract(), Operations: []plugin.Operation{{Name: "open"}, {Name: "read"}, {Name: "close"}}},
		},
	}
}

// CapabilityOperation maps a src/ctn/contract/inference capability to its contract
// operation. A provider that does not advertise a capability must return
// ErrUnsupported for that operation.
func CapabilityOperation(c inference.Capability) (string, bool) {
	switch c {
	case inference.CapabilityGenerate:
		return OpGenerate, true
	case inference.CapabilityStream:
		return OpStream, true
	case inference.CapabilityEmbed:
		return OpEmbed, true
	case inference.CapabilityTranscribe:
		return OpTranscribe, true
	case inference.CapabilitySynthesize:
		return OpSynthesize, true
	case inference.CapabilityModelListing:
		return OpModels, true
	default:
		return "", false
	}
}
