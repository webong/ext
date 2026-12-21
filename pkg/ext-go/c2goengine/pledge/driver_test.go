//go:build ext_c2go && ((darwin && amd64) || (darwin && arm64) || (linux && amd64) || (linux && arm64))

package pledge_test

import (
	"testing"

	native "github.com/webong/ext/pkg/ext-go/c2goengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cengine/driver"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/pledgetest"
)

// TestTranslatedDriver holds the binding, over the translated engine, to the checks every driver
// passes (see pledgetest).
func TestTranslatedDriver(t *testing.T) {
	lib, err := native.Bind()
	if err != nil {
		t.Fatal(err)
	}
	pledgetest.Run(t, "c2go", lib)
}

// TestDefaultChoosesTheTranslation checks that importing this package is how a program chooses c2go:
// with no shared library to find, cengine/pledge.Default reaches the engine through it.
func TestDefaultChoosesTheTranslation(t *testing.T) {
	t.Setenv("EXT_PLEDGE_LIBRARY", "")
	t.Setenv(driver.Environment, "")
	if got := library.Registered(pledge.Prefix); len(got) != 1 || got[0] != driver.C2Go {
		t.Fatalf("Registered(%s) = %v, want [c2go]", pledge.Prefix, got)
	}
	lib, err := pledge.Default()
	if err != nil {
		t.Fatal(err)
	}
	if out, err := lib.EngineCall("protocol.negotiate", []byte(`{"preferred":["ext.io.pc/v1"],"offered":["ext.io.pc/v1"]}`)); err != nil || string(out) != `"ext.io.pc/v1"` {
		t.Fatalf("a service call through the default driver = %s, %v", out, err)
	}
}
