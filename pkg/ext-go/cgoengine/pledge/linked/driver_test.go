//go:build cgo && ext_pledge_cgo

package linked_test

import (
	"os"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge/pledgetest"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/linked"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/plugintest/enginetest"
)

func TestMain(m *testing.M) {
	enginetest.MaybeServeGuest()
	os.Exit(m.Run())
}

// TestLinkedDriver holds the binding, over the C library linked into this test, to the checks
// every driver passes (see pledgetest).
func TestLinkedDriver(t *testing.T) {
	lib, err := linked.Bind()
	if err != nil {
		t.Fatal(err)
	}
	pledgetest.Run(t, "cgo", lib)
}
