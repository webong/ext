//go:build cgo && ext_ledger_cgo

package ledger_test

import (
	"context"

	"github.com/webong/ext/pkg/ext-go/cengine/driver"
	model "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/ledger/ledgertest"
	native "github.com/webong/ext/pkg/ext-go/cgoengine/ledger"
	"testing"
)

func TestLinkedLedgerConformance(t *testing.T) {
	l, err := native.Bind()
	if err != nil {
		t.Fatal(err)
	}
	b := ledgertest.Backend{Durable: true, Open: func(t testing.TB, dir string, o model.Options) model.Store {
		s, err := l.OpenStore(context.Background(), "file", dir, o)
		if err != nil {
			t.Fatal(err)
		}
		return s
	}}
	ledgertest.Run(t, b)
	ledgertest.RunBehaviour(t, b)
}

// TestDefaultChoosesTheLinkedLedger checks that importing this package is how a program chooses cgo:
// with no shared library to find, cengine/ledger.Default opens a store through it.
func TestDefaultChoosesTheLinkedLedger(t *testing.T) {
	t.Setenv("EXT_LEDGER_LIBRARY", "")
	t.Setenv(driver.Environment, "")
	l, err := model.Default()
	if err != nil {
		t.Fatal(err)
	}
	s, err := l.OpenStore(context.Background(), "memory", "", model.Options{})
	if err != nil {
		t.Fatal(err)
	}
	if err := s.Close(); err != nil {
		t.Fatal(err)
	}
	t.Setenv(driver.Environment, "purego")
	if _, err := model.Default(); err == nil {
		t.Fatal("EXT_ENGINE=purego with no shared library bound anyway")
	}
}
