#!/usr/bin/env python3
"""Writes the hand-made WebAssembly modules of the bridge cases.

The bridge cases (lib/pledge/testdata/v1/bridge-cases.json) use, beside the reactors the Rust SDK
builds, a few small modules no toolchain would emit on purpose: a command, a module that imports
what the reactor ABI does not offer, one missing an export, one of another ABI version, and reactors
that answer the handshake and then trap or report an impossible response length. They are encoded
here, byte by byte, into lib/pledge/testdata/v1/bridge-modules.json as hex, so every bridge in every
language reads the same bytes and none needs a WebAssembly toolchain.

  scripts/bridge-modules.py          write bridge-modules.json
  scripts/bridge-modules.py --check  fail if bridge-modules.json is not what this would write

Each generated reactor answers the handshake with lib/pledge/testdata/v1/descriptor.json, the
reference conformance descriptor, byte for byte.
"""
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
TESTDATA = ROOT / "lib/pledge/testdata/v1"
OUT = TESTDATA / "bridge-modules.json"

MAX_FRAME = 24 * 1024 * 1024
I32, I64 = 0x7F, 0x7E
DESCRIPTOR_AT = 1024
HEAP_AT = 65536


def uleb(n):
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        if n:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def sleb(n):
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        if (n == 0 and not b & 0x40) or (n == -1 and b & 0x40):
            out.append(b)
            return bytes(out)
        out.append(b | 0x80)


def name(s):
    b = s.encode()
    return uleb(len(b)) + b


def vec(items):
    return uleb(len(items)) + b"".join(items)


def section(sid, body):
    return bytes([sid]) + uleb(len(body)) + body


def functype(params, results):
    return b"\x60" + vec([bytes([p]) for p in params]) + vec([bytes([r]) for r in results])


def module(types=(), imports=(), funcs=(), memory=None, globals_=(), exports=(), codes=(), data=()):
    out = b"\x00asm\x01\x00\x00\x00"
    if types:
        out += section(1, vec(list(types)))
    if imports:
        out += section(2, vec(list(imports)))
    if funcs:
        out += section(3, vec([uleb(t) for t in funcs]))
    if memory is not None:
        out += section(5, vec([b"\x00" + uleb(memory)]))
    if globals_:
        out += section(6, vec(list(globals_)))
    if exports:
        out += section(7, vec([name(n) + bytes([kind]) + uleb(i) for n, kind, i in exports]))
    if codes:
        out += section(10, vec([uleb(len(c)) + c for c in codes]))
    if data:
        out += section(11, vec(list(data)))
    return out


def body(code, locals_=()):
    return vec([uleb(n) + bytes([t]) for n, t in locals_]) + code + b"\x0b"


FUNC, MEMORY = 0, 2
# Instructions used below.
UNREACHABLE, NOP, IF, ELSE, END, RETURN = b"\x00", b"\x01", b"\x04", b"\x05", b"\x0b", b"\x0f"
DROP = b"\x1a"


def local_get(i):
    return b"\x20" + uleb(i)


def local_set(i):
    return b"\x21" + uleb(i)


def global_get(i):
    return b"\x23" + uleb(i)


def global_set(i):
    return b"\x24" + uleb(i)


def i32(n):
    return b"\x41" + sleb(n)


def i64(n):
    return b"\x42" + sleb(n)


I32_STORE = b"\x36\x02\x00"  # align 4, offset 0
I32_EQ, I32_EQZ, I32_ADD, I32_AND, I32_GT_U, I32_MUL = b"\x46", b"\x45", b"\x6a", b"\x71", b"\x4b", b"\x6c"
MEMORY_SIZE = b"\x3f\x00"
MEMORY_COPY = b"\xfc\x0a\x00\x00"
VOID_BLOCK, I32_BLOCK = b"\x40", b"\x7f"


def reactor(abi_version, invoke, missing=None):
    """A reactor with every ext_pledge_guest_* export (but `missing`). Its handshake copies the
    descriptor into the response; invoke runs the given code with the call's parameters as locals
    0 to 6 (handle, operation, request, request_len, response, capacity, written)."""
    descriptor = (TESTDATA / "descriptor.json").read_bytes().rstrip(b"\n")
    types = [
        functype([], [I32]),  # 0 abi_version
        functype([], [I64]),  # 1 open
        functype([I64, I32, I32, I32, I32, I32, I32], [I32]),  # 2 call
        functype([I64], []),  # 3 close
        functype([I32], [I32]),  # 4 alloc
        functype([I32, I32], []),  # 5 free
    ]
    handshake = (
        local_get(1) + i32(1) + I32_EQ + IF + VOID_BLOCK
        + local_get(4) + i32(DESCRIPTOR_AT) + i32(len(descriptor)) + MEMORY_COPY
        + local_get(6) + i32(len(descriptor)) + I32_STORE
        + i32(0) + RETURN
        + END
    )
    # alloc(size): 0 for size 0 or no room; otherwise a 16-byte-aligned bump pointer.
    alloc = (
        local_get(0) + I32_EQZ + IF + VOID_BLOCK + i32(0) + RETURN + END
        + global_get(0) + i32(15) + I32_ADD + i32(-16) + I32_AND + local_set(1)
        + local_get(1) + local_get(0) + I32_ADD + MEMORY_SIZE + i32(65536) + I32_MUL + I32_GT_U
        + IF + VOID_BLOCK + i32(0) + RETURN + END
        + local_get(1) + local_get(0) + I32_ADD + global_set(0)
        + local_get(1)
    )
    codes = [
        body(i32(abi_version)),
        body(i64(1)),
        body(handshake + invoke),
        body(b""),
        body(alloc, locals_=[(1, I32)]),
        body(b""),
    ]
    exports = [("memory", MEMORY, 0)] + [
        (n, FUNC, i)
        for i, n in enumerate(
            ["ext_pledge_guest_abi_version", "ext_pledge_guest_open", "ext_pledge_guest_call",
             "ext_pledge_guest_close", "ext_pledge_guest_alloc", "ext_pledge_guest_free"])
        if n != missing
    ]
    pages = MAX_FRAME // 65536 + 16  # the response buffer, the heap start and the requests
    heap = b"\x7f\x01" + i32(HEAP_AT) + END  # mutable i32 global
    data = b"\x00" + i32(DESCRIPTOR_AT) + END + uleb(len(descriptor)) + descriptor
    return module(types=types, funcs=range(6), memory=pages, globals_=[heap], exports=exports,
                  codes=codes, data=[data])


def command():
    """A command: it exports _start, which a bridge must refuse."""
    return module(types=[functype([], [])], funcs=[0], exports=[("_start", FUNC, 0)], codes=[body(b"")])


def forbidden_import():
    """Imports wasi_snapshot_preview1.fd_read, which the reactor ABI does not offer."""
    imp = name("wasi_snapshot_preview1") + name("fd_read") + b"\x00" + uleb(0)
    return module(types=[functype([I32, I32, I32, I32], [I32])], imports=[imp])


MODULES = {
    "command": command,
    "forbidden-import": forbidden_import,
    "missing-free": lambda: reactor(1, UNREACHABLE, missing="ext_pledge_guest_free"),
    "abi-version-2": lambda: reactor(2, UNREACHABLE),
    # Answers the handshake, then traps in every invocation.
    "trap-on-invoke": lambda: reactor(1, UNREACHABLE),
    # Answers the handshake, then reports one byte more than the capacity it was given.
    "impossible-length": lambda: reactor(1, local_get(6) + i32(MAX_FRAME + 1) + I32_STORE + i32(0)),
}


def render():
    lines = ['  "%s": "%s"' % (key, make().hex()) for key, make in MODULES.items()]
    return "{\n" + ",\n".join(lines) + "\n}\n"


def main():
    if sys.argv[1:] not in ([], ["--check"]):
        print(__doc__, file=sys.stderr)
        return 2
    want = render()
    if sys.argv[1:] == ["--check"]:
        if not OUT.exists() or OUT.read_text() != want:
            print("%s is stale: run scripts/bridge-modules.py" % OUT.relative_to(ROOT), file=sys.stderr)
            return 1
        return 0
    OUT.write_text(want)
    return 0


if __name__ == "__main__":
    sys.exit(main())
