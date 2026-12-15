package app

import (
	"fmt"
	"io"

	hosttrust "github.com/webong/ext/pkg/ext-go/engine/plugin/host/trust"
	"github.com/webong/ext/src/ctn/internal/adapter"
)

// adapterCommand lists the adapters installed for this user. The store and the
// trust decisions are shared with every other ext product, so an adapter that
// was installed and trusted through ctx is already available here.
func adapterCommand(args []string, stdout, stderr io.Writer) int {
	if len(args) != 1 || args[0] != "ls" {
		fmt.Fprintln(stderr, "ctn: usage: ctn adapter ls")
		return 2
	}
	store := adapter.Open()
	installed, err := store.List()
	if err != nil {
		fmt.Fprintf(stderr, "ctn: %v\n", err)
		return 1
	}
	for _, a := range installed {
		state := "untrusted"
		if trust, err := store.TrustState(a); err == nil && trust == hosttrust.Trusted {
			state = "trusted"
		}
		known := ""
		if !adapter.KnownRuntime(a.Runtime) {
			known = " (runtime unknown to this host)"
		}
		fmt.Fprintf(stdout, "%s\t%s\t%s%s\n", a.Name, a.Runtime, state, known)
	}
	return 0
}
