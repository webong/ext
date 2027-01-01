"""The engine's C libraries (``ext_ledger``, ``ext_agenda`` and any that follows) through the one
interface they all have: a library opens objects, runs operations with JSON in and out, and
describes itself.

    from ext_io import engine

    ledger = engine.Library("ext_ledger")       # EXT_LEDGER_LIBRARY, or libext_ledger on the loader path
    with ledger.open("store", backend="file", path="/var/lib/app/graph") as store:
        store.call("register", schema={"namespace": "app.jobs", "version": "1"})
        store.call("apply", transaction={"namespace": "app.jobs",
                                         "vertices": [{"id": "a", "kind": "app.jobs/job"}]})

What a library can do, and what each operation takes and returns, is ``Library.description`` (its
``interface.json``); nothing here knows one library from another. Standard library only, and
importing this module loads no library. To run addons use ``ext_io.host``, which serves their
callbacks as well.
"""
import ctypes
import ctypes.util
import json
import os
import re
import sys
import weakref

__all__ = ["EngineError", "Library", "Object"]


class EngineError(Exception):
    """A library refused or failed: ``status`` is its code by name (``invalid``, ``not_found`` ...)."""

    def __init__(self, status, action):
        self.status = status
        super().__init__("%s: %s" % (action, status))


def _path(name, path):
    variable = name.upper() + "_LIBRARY"
    path = path or os.environ.get(variable)
    if path:
        return os.path.abspath(os.fspath(path))
    found = ctypes.util.find_library(name)
    if found:
        return found
    if sys.platform == "win32":
        return name + ".dll"
    return "lib%s.%s" % (name, "dylib" if sys.platform == "darwin" else "so")


class Library:
    """One library of the engine, by its prefix, from the shared library at ``path``. OSError when
    it cannot be loaded; EngineError ``unsupported`` when it is another library or another version
    of the interface. May be used from several threads."""

    def __init__(self, name, path=None):
        if not re.fullmatch("[a-z][a-z0-9_]*", name):
            raise ValueError("%r is not a library's prefix" % (name,))
        lib = ctypes.CDLL(_path(name, path))
        P, S = ctypes.POINTER, ctypes.c_size_t
        self.name = name
        try:
            self._abi = lib[name + "_abi_version"]
            self._open = lib[name + "_open"]
            self._call = lib[name + "_call"]
            self._close = lib[name + "_close"]
            self._free = lib[name + "_free"]
            self._code_name = lib[name + "_code_name"]
        except AttributeError as error:
            raise OSError("not %s: %s" % (name, error)) from None
        self._abi.argtypes, self._abi.restype = [], ctypes.c_uint32
        self._open.argtypes, self._open.restype = [ctypes.c_char_p, S, P(ctypes.c_uint64)], ctypes.c_int32
        self._call.argtypes = [ctypes.c_uint64, ctypes.c_char_p, ctypes.c_char_p, S, P(ctypes.c_void_p), P(S)]
        self._call.restype = ctypes.c_int32
        self._close.argtypes, self._close.restype = [ctypes.c_uint64], ctypes.c_int32
        self._free.argtypes, self._free.restype = [ctypes.c_void_p], None
        self._code_name.argtypes, self._code_name.restype = [ctypes.c_int32], ctypes.c_char_p
        #: The library's own description: its objects, their operations, and what each takes.
        self.description = self._run(0, "describe", {})
        if self.description.get("library") != name or self.description.get("abi_version") != self._abi():
            raise EngineError("unsupported", name)

    def call(self, operation, /, **input):
        """Runs one of the library's own operations and returns its result."""
        return self._run(0, operation, input)

    def open(self, kind, /, **config):
        """Opens an object of ``kind``. An Object as a value stands for its handle, and is kept
        open while the new object is."""
        return Object(self, kind, config)

    def _error(self, status, action):
        name = self._code_name(status)
        return EngineError(name.decode("ascii") if name else "unknown", action)

    def _run(self, handle, operation, input):
        data = _encode(input)
        out, size = ctypes.c_void_p(), ctypes.c_size_t()
        status = self._call(handle, operation.encode("utf-8"), data, len(data), ctypes.byref(out), ctypes.byref(size))
        try:
            if status:
                raise self._error(status, "%s %s" % (self.name, operation))
            return json.loads(ctypes.string_at(out, size.value).decode("utf-8")) if out else None
        finally:
            self._free(out)


class Object:
    """An object a library opened (``Library.open``), closed by ``close``, by leaving a ``with``
    block or when nothing refers to it. May be used from several threads."""

    def __init__(self, library, kind, config):
        self.library, self.kind = library, kind
        self._keep = [value for value in config.values() if isinstance(value, Object)]
        config = {name: value._handle if isinstance(value, Object) else value for name, value in config.items()}
        data = _encode(dict(config, object=kind))
        handle = ctypes.c_uint64()
        status = library._open(data, len(data), ctypes.byref(handle))
        if status:
            raise library._error(status, "%s open %s" % (library.name, kind))
        self._handle = handle.value
        # Its arguments hold the objects it is built on, so they are closed after it.
        self._release = weakref.finalize(self, _release, library, self._handle, self._keep)

    def call(self, operation, /, **input):
        """Runs one operation and returns its result. It blocks until the library answers; where
        the operation takes ``timeout_ms``, that bounds the wait. EngineError ``closed`` once the
        object is closed."""
        if not self._release.alive:
            raise EngineError("closed", "%s %s" % (self.library.name, operation))
        return self.library._run(self._handle, operation, input)

    def close(self):
        """Closes the object; closing it again does nothing. EngineError ``busy`` while another open
        object is built on it, and then it stays open."""
        if not self._release.alive:
            return
        status = self.library._close(self._handle)
        if status:
            raise self.library._error(status, "%s close %s" % (self.library.name, self.kind))
        self._release.detach()
        self._keep = []

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


def _release(library, handle, keep):
    library._close(handle)


def _encode(value):
    return json.dumps(value, separators=(",", ":"), ensure_ascii=False, allow_nan=False).encode("utf-8")
