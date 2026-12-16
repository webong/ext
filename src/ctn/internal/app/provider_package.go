package app

import (
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/host/store"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

// sealProvider copies a compiled provider into the new directory outputDir and has the engine
// seal it for the target (the current platform when goos and goarch are empty), declaring the
// bridge's descriptor and one argv entrypoint speaking protocol. Nothing is installed or trusted.
func sealProvider(descriptor pledge.Descriptor, protocol, binary, outputDir, goos, goarch string) (packagekit.Manifest, error) {
	return store.SealExecutable(store.ExecutablePackage{Descriptor: descriptor, Protocol: protocol, Binary: binary, OutputDir: outputDir, OS: goos, Arch: goarch})
}
