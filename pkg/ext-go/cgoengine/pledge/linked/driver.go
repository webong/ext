//go:build cgo && ext_pledge_cgo

// Package linked is the cgo driver of lib/pledge: the engine's library interface (ext_pledge_open,
// _call, _close) through a C library linked into the program. It is a transport only; the Go API is
// cengine/pledge, the same over every driver. It carries no C and names no library to link: supply
// the engine's headers and library through CGO_CFLAGS and CGO_LDFLAGS, as ext bundle fetch -driver
// cgo does (a static library also needs -DEXT_PLEDGE_HOST_STATIC in CGO_CFLAGS).
package linked

/*
#include <stdlib.h>
#include <ext_pledge_host.h>
*/
import "C"

import (
	"unsafe"

	"github.com/webong/ext/pkg/ext-go/cengine/driver"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
)

// A program that imports this package (built with cgo and ext_pledge_cgo) has the cgo driver:
// cengine/pledge.Default chooses it unless EXT_ENGINE names another.
func init() { library.Register(pledge.Prefix, driver.CGo, linked{}) }

type linked struct{}

func (linked) Prefix() string     { return pledge.Prefix }
func (linked) ABIVersion() uint32 { return uint32(C.ext_pledge_abi_version()) }

func code(op string, rc C.ext_pledge_status) error {
	if rc == 0 {
		return nil
	}
	return &library.CodeError{Library: pledge.Prefix, Op: op, Code: int32(rc), Name: C.GoString(C.ext_pledge_code_name(C.int32_t(rc)))}
}

// cbytes copies b into C memory the caller frees; an empty b is one zero byte, so the pointer is
// never nil.
func cbytes(b []byte) unsafe.Pointer {
	if len(b) == 0 {
		return C.calloc(1, 1)
	}
	return C.CBytes(b)
}

func (linked) Open(config []byte) (uint64, error) {
	p := cbytes(config)
	defer C.free(p)
	var h C.uint64_t
	err := code("open", C.ext_pledge_open((*C.char)(p), C.size_t(len(config)), &h))
	return uint64(h), err
}

func (linked) Call(h uint64, op string, input []byte) ([]byte, error) {
	name := C.CString(op)
	defer C.free(unsafe.Pointer(name))
	p := cbytes(input)
	defer C.free(p)
	var out *C.char
	var n C.size_t
	rc := C.ext_pledge_call(C.uint64_t(h), name, (*C.char)(p), C.size_t(len(input)), &out, &n)
	if out != nil {
		defer C.ext_pledge_free(unsafe.Pointer(out))
	}
	if err := code(op, rc); err != nil {
		return nil, err
	}
	if out == nil {
		return []byte("null"), nil
	}
	return C.GoBytes(unsafe.Pointer(out), C.int(n)), nil
}

func (linked) Close(h uint64) error { return code("close", C.ext_pledge_close(C.uint64_t(h))) }

// Driver is the linked engine as a library.Driver.
func Driver() library.Driver { return linked{} }

// Bind binds cengine/pledge to the linked engine. It never falls back to another driver.
func Bind() (*pledge.Library, error) {
	i, err := library.FromDriver(linked{}, pledge.Prefix, pledge.ABIVersion)
	if err != nil {
		return nil, err
	}
	return pledge.BindInterface(i)
}
