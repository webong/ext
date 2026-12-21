//go:build ext_c2go && ((darwin && amd64) || (darwin && arm64) || (linux && amd64) || (linux && arm64))

package ccgo

import (
	"unsafe"

	enginedriver "github.com/webong/ext/pkg/ext-go/cengine/driver"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"modernc.org/libc"
)

// A program has the c2go driver of lib/pledge when it imports this package (through
// c2goengine/pledge, or as the package ext bundle fetch -driver c2go writes from it):
// cengine/pledge.Default chooses it over purego unless EXT_ENGINE names another.
func init() { library.Register(pledgePrefix, enginedriver.C2Go, Driver{}) }

// Driver transports lib/pledge's library interface (ext_pledge_open, _call, _close) through the
// translated C, as the cgo driver does through the linked library. It is a transport only; the Go
// API is cengine/pledge.
type Driver struct{}

const pledgePrefix = "ext_pledge"

func (Driver) Prefix() string { return pledgePrefix }
func (Driver) ABIVersion() uint32 {
	t := libc.NewTLS()
	defer t.Close()
	return uint32(ext_pledge_abi_version(t))
}

func interfaceStatus(t *libc.TLS, op string, rc ext_pledge_status) error {
	if rc == 0 {
		return nil
	}
	return &library.CodeError{Library: pledgePrefix, Op: op, Code: int32(rc), Name: libc.GoString(ext_pledge_code_name(t, int32(rc)))}
}

// cBytes copies b into C memory the caller frees, with a terminating zero; an empty b is one zero
// byte, so the pointer is never nil.
func cBytes(t *libc.TLS, b []byte) (uintptr, error) {
	p := libc.Xmalloc(t, uint64(len(b)+1))
	if p == 0 {
		return 0, &library.CodeError{Library: pledgePrefix, Name: "unavailable"}
	}
	copy(unsafe.Slice((*byte)(unsafe.Pointer(p)), len(b)+1), append(b[:len(b):len(b)], 0))
	return p, nil
}

func (Driver) Open(config []byte) (uint64, error) {
	t := libc.NewTLS()
	defer t.Close()
	p, err := cBytes(t, config)
	if err != nil {
		return 0, err
	}
	defer libc.Xfree(t, p)
	slot := libc.Xcalloc(t, 1, 8)
	if slot == 0 {
		return 0, &library.CodeError{Library: pledgePrefix, Name: "unavailable"}
	}
	defer libc.Xfree(t, slot)
	rc := ext_pledge_open(t, p, uint64(len(config)), slot)
	return *(*uint64)(unsafe.Pointer(slot)), interfaceStatus(t, "open", rc)
}

func (Driver) Call(h uint64, op string, input []byte) ([]byte, error) {
	t := libc.NewTLS()
	defer t.Close()
	name, err := libc.CString(op)
	if err != nil {
		return nil, err
	}
	defer libc.Xfree(t, name)
	p, err := cBytes(t, input)
	if err != nil {
		return nil, err
	}
	defer libc.Xfree(t, p)
	slots := libc.Xcalloc(t, 2, 8)
	if slots == 0 {
		return nil, &library.CodeError{Library: pledgePrefix, Name: "unavailable"}
	}
	defer libc.Xfree(t, slots)
	rc := ext_pledge_call(t, h, name, p, uint64(len(input)), slots, slots+8)
	out := *(*uintptr)(unsafe.Pointer(slots))
	n := *(*uint64)(unsafe.Pointer(slots + 8))
	if out != 0 {
		defer ext_pledge_free(t, out)
	}
	if err := interfaceStatus(t, op, rc); err != nil {
		return nil, err
	}
	if out == 0 {
		return []byte("null"), nil
	}
	return append([]byte(nil), unsafe.Slice((*byte)(unsafe.Pointer(out)), int(n))...), nil
}

func (Driver) Close(h uint64) error {
	t := libc.NewTLS()
	defer t.Close()
	return interfaceStatus(t, "close", ext_pledge_close(t, h))
}
