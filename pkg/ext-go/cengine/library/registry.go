package library

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"sync"

	"github.com/webong/ext/pkg/ext-go/cengine/driver"
)

// The drivers a program carries for each library, by prefix. A driver that is built into the program
// (cgo links the C library, c2go is its translation) registers from its package's init, so a program
// has one exactly when it imports that package. purego needs no registration: it opens a built copy of
// the library when the program runs (Shared).
var (
	registryMu sync.Mutex
	registry   = map[string]map[driver.Name]Driver{}
)

// Register records d as the driver called name of the library prefix (such as ext_pledge). Only cgo
// and c2go register; a second, different driver under the same name is a build mistake and panics.
func Register(prefix string, name driver.Name, d Driver) {
	if !libraryName.MatchString(prefix) || d == nil || d.Prefix() != prefix {
		panic(fmt.Sprintf("library: registering an invalid %s driver of %q", name, prefix))
	}
	if name != driver.CGo && name != driver.C2Go {
		panic(fmt.Sprintf("library: %q is not a driver that registers (cgo or c2go)", name))
	}
	registryMu.Lock()
	defer registryMu.Unlock()
	drivers := registry[prefix]
	if drivers == nil {
		drivers = map[driver.Name]Driver{}
		registry[prefix] = drivers
	}
	if previous, ok := drivers[name]; ok && previous != d {
		panic(fmt.Sprintf("library: two %s drivers of %s are registered", name, prefix))
	}
	drivers[name] = d
}

// Registered lists the drivers registered for prefix, in driver.Order.
func Registered(prefix string) []driver.Name {
	registryMu.Lock()
	defer registryMu.Unlock()
	var out []driver.Name
	for _, name := range driver.Order() {
		if _, ok := registry[prefix][name]; ok {
			out = append(out, name)
		}
	}
	return out
}

func registered(prefix string, name driver.Name) Driver {
	registryMu.Lock()
	defer registryMu.Unlock()
	return registry[prefix][name]
}

// Shared says where a program finds the built copy of a library that purego opens: the path in the
// environment variable Env, else the copy the program carries (Provide), else File, the platform's
// name for the library (libFile.so, libFile.dylib or File.dll), in ext-lib beside the executable,
// where Ext's release bundle lays it out.
type Shared struct {
	Env  string // such as EXT_PLEDGE_LIBRARY
	File string // such as ext_pledge_host
}

// Open opens the copy of the library prefix that s finds.
func (s Shared) Open(prefix string) (*Library, error) {
	if s.Env != "" {
		if path := os.Getenv(s.Env); path != "" {
			return Open(path)
		}
	}
	if _, ok := Provided(prefix); ok {
		return OpenProvided(prefix, "")
	}
	if s.File == "" {
		return nil, fmt.Errorf("%s: %w", prefix, ErrNotProvided)
	}
	exe, err := os.Executable()
	if err != nil {
		return nil, err
	}
	return Open(filepath.Join(filepath.Dir(exe), "ext-lib", SharedFile(s.File)))
}

// SharedFile is the platform's file name for the shared library called name.
func SharedFile(name string) string {
	switch runtime.GOOS {
	case "darwin":
		return "lib" + name + ".dylib"
	case "windows":
		return name + ".dll"
	default:
		return "lib" + name + ".so"
	}
}

type candidate struct {
	name driver.Name
	open func() (*Interface, error)
}

func (c candidate) Name() driver.Name { return c.name }
func (candidate) Available() bool     { return true }

// Select returns the interface of the library prefix, at ABI version abi, through the driver want: a
// registered cgo or c2go driver, or purego over the copy shared finds. With driver.Auto (or an empty
// name) it takes the first this program holds in driver.Order, so purego when no driver registered. A
// named driver the program does not hold is an error, never another driver. It also returns the name
// of the driver it used.
func Select(prefix string, abi uint32, want driver.Name, shared Shared) (*Interface, driver.Name, error) {
	var candidates []candidate
	for _, name := range Registered(prefix) {
		d := registered(prefix, name)
		candidates = append(candidates, candidate{name, func() (*Interface, error) { return FromDriver(d, prefix, abi) }})
	}
	candidates = append(candidates, candidate{driver.PureGo, func() (*Interface, error) {
		lib, err := shared.Open(prefix)
		if err != nil {
			return nil, err
		}
		return BindInterface(lib, prefix, abi)
	}})
	c, err := driver.Choose(candidates, want, nil)
	if err != nil {
		if errors.Is(err, driver.ErrUnavailable) {
			return nil, "", fmt.Errorf("%s: %w (a program has the cgo or c2go driver of a library when it imports the package ext bundle fetch -driver cgo|c2go writes)", prefix, err)
		}
		return nil, "", err
	}
	i, err := c.open()
	if err != nil {
		if c.name == driver.PureGo {
			hint := "ext bundle fetch -lib " + prefix + " -driver purego embeds one"
			if shared.Env != "" {
				hint = "set " + shared.Env + " to its shared library, or " + hint
			}
			return nil, "", fmt.Errorf("%s through purego (%s): %w", prefix, hint, err)
		}
		return nil, "", err
	}
	return i, c.name, nil
}
