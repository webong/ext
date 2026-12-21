package library_test

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/driver"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

// fakeDriver answers the interface of the library ext_registry_test without any C.
type fakeDriver struct{ prefix string }

func (f fakeDriver) Prefix() string                            { return f.prefix }
func (fakeDriver) ABIVersion() uint32                          { return 1 }
func (fakeDriver) Open([]byte) (uint64, error)                 { return 1, nil }
func (fakeDriver) Call(uint64, string, []byte) ([]byte, error) { return []byte("null"), nil }
func (fakeDriver) Close(uint64) error                          { return nil }

func TestRegisteredDriversAreSelected(t *testing.T) {
	const prefix = "ext_registry_test"
	t.Setenv("EXT_REGISTRY_TEST_LIBRARY", "")
	shared := library.Shared{Env: "EXT_REGISTRY_TEST_LIBRARY"}
	if got := library.Registered(prefix); len(got) != 0 {
		t.Fatalf("Registered before any registration = %v", got)
	}
	// Without a registered driver Auto is purego, which finds no copy here: an error that says how
	// to provide one, never another driver.
	if _, _, err := library.Select(prefix, 1, driver.Auto, shared); err == nil || !strings.Contains(err.Error(), "EXT_REGISTRY_TEST_LIBRARY") {
		t.Fatalf("Select(auto) with no driver = %v", err)
	}
	library.Register(prefix, driver.C2Go, fakeDriver{prefix})
	library.Register(prefix, driver.C2Go, fakeDriver{prefix}) // the same driver again is harmless
	if got := library.Registered(prefix); len(got) != 1 || got[0] != driver.C2Go {
		t.Fatalf("Registered = %v", got)
	}
	i, name, err := library.Select(prefix, 1, driver.Auto, shared)
	if err != nil || name != driver.C2Go || i.Prefix() != prefix {
		t.Fatalf("Select(auto) = %v, %q, %v; want the c2go driver", i, name, err)
	}
	if _, _, err := library.Select(prefix, 1, driver.CGo, shared); !errors.Is(err, driver.ErrUnavailable) {
		t.Fatalf("Select(cgo) with only c2go registered = %v, want ErrUnavailable", err)
	}
	if _, _, err := library.Select(prefix, 2, driver.C2Go, shared); err == nil {
		t.Fatal("Select at another ABI version succeeded")
	}
	if _, _, err := library.Select(prefix, 1, driver.PureGo, shared); err == nil {
		t.Fatal("Select(purego) used another driver")
	}
	if _, _, err := library.Select(prefix, 1, "go", shared); !errors.Is(err, driver.ErrUnknown) {
		t.Fatalf("Select(go) = %v, want ErrUnknown", err)
	}
}

func TestRegisterRefusesMistakes(t *testing.T) {
	for name, register := range map[string]func(){
		"purego":       func() { library.Register("ext_registry_refused", driver.PureGo, fakeDriver{"ext_registry_refused"}) },
		"other prefix": func() { library.Register("ext_registry_refused", driver.CGo, fakeDriver{"ext_other"}) },
		"nil":          func() { library.Register("ext_registry_refused", driver.CGo, nil) },
		"second": func() {
			library.Register("ext_registry_twice", driver.CGo, fakeDriver{"ext_registry_twice"})
			library.Register("ext_registry_twice", driver.CGo, &fakeDriver{"ext_registry_twice"})
		},
	} {
		t.Run(name, func(t *testing.T) {
			defer func() {
				if recover() == nil {
					t.Error("Register did not panic")
				}
			}()
			register()
		})
	}
}

func TestSharedReadsItsEnvironmentFirst(t *testing.T) {
	missing := filepath.Join(t.TempDir(), library.SharedFile("absent"))
	t.Setenv("EXT_REGISTRY_TEST_LIBRARY", missing)
	_, err := library.Shared{Env: "EXT_REGISTRY_TEST_LIBRARY", File: "absent"}.Open("ext_registry_test")
	if err == nil || !strings.Contains(err.Error(), missing) && !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("Shared.Open = %v, want the error of opening %s", err, missing)
	}
}
