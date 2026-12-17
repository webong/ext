//go:build cgo && ext_pledge_cgo

package linked_test

import (
	"os"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/driver"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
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

// TestDefaultChoosesTheLinkedDriver checks that importing this package is how a program chooses cgo:
// with no shared library to find, cengine/pledge.Default reaches the engine through it, and naming
// purego in EXT_ENGINE gets purego or an error, never the linked driver.
func TestDefaultChoosesTheLinkedDriver(t *testing.T) {
	t.Setenv("EXT_PLEDGE_LIBRARY", "")
	t.Setenv(driver.Environment, "")
	if got := library.Registered(pledge.Prefix); len(got) != 1 || got[0] != driver.CGo {
		t.Fatalf("Registered(%s) = %v, want [cgo]", pledge.Prefix, got)
	}
	lib, err := pledge.Default()
	if err != nil {
		t.Fatal(err)
	}
	if out, err := lib.EngineCall("protocol.negotiate", []byte(`{"preferred":["ext.io.pc/v1"],"offered":["ext.io.pc/v1"]}`)); err != nil || string(out) != `"ext.io.pc/v1"` {
		t.Fatalf("a service call through the default driver = %s, %v", out, err)
	}
	t.Setenv(driver.Environment, "purego")
	if _, err := pledge.Default(); err == nil {
		t.Fatal("EXT_ENGINE=purego with no shared library bound anyway")
	}
}
