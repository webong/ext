package model

import plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"

// Descriptor is what a model.tensor/v1 provider declares. Sealing it with the
// provider's executable is the engine's (ext package pack --descriptor, or
// SealExecutable in cgoengine/pledge/host/store).
func Descriptor(identity plugin.Identity) plugin.Descriptor {
	return plugin.Descriptor{
		APIVersion: plugin.APIVersion,
		Identity:   identity,
		Contracts:  []plugin.Contract{{ContractRef: ContractRef, Operations: []plugin.Operation{{Name: "infer", Surface: "action"}}}},
	}
}
