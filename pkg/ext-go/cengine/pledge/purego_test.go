package pledge_test

import (
	"os"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/pledgetest"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/plugintest/enginetest"
)

func TestMain(m *testing.M) {
	enginetest.MaybeServeGuest()
	os.Exit(m.Run())
}

// TestPuregoDriver holds the binding, loaded as a shared library through purego, to the checks
// every driver passes (see pledgetest).
func TestPuregoDriver(t *testing.T) {
	path := os.Getenv("EXT_PLEDGE_LIBRARY")
	if path == "" {
		t.Skip("requires EXT_PLEDGE_LIBRARY")
	}
	native, err := library.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	lib, err := pledge.Bind(native)
	if err != nil {
		t.Fatal(err)
	}
	pledgetest.Run(t, "purego", lib)
}
