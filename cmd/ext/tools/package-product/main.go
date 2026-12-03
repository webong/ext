// package-product writes the manifest for one first-party command package.
// Usage: package-product PRODUCT VERSION GOOS GOARCH EXECUTABLE
package main

import (
	"fmt"
	"os"
	"path/filepath"

	"github.com/webong/ext/cmd/ext/internal/pkgcmd"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/store"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/storelayout"
)

func main() {
	if len(os.Args) != 6 {
		fmt.Fprintln(os.Stderr, "usage: package-product PRODUCT VERSION GOOS GOARCH EXECUTABLE")
		os.Exit(2)
	}
	product, version, goos, goarch, executable := os.Args[1], os.Args[2], os.Args[3], os.Args[4], os.Args[5]
	m, err := pkgcmd.ProductManifest(product, version, executable)
	if err == nil {
		m.Artifacts[0].OS, m.Artifacts[0].Arch = goos, goarch
		err = store.WriteManifestAt(filepath.Dir(executable), storelayout.ExtManifest, m)
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
