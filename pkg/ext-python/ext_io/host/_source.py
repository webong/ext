"""python-source guests (docs/adr-source-guests.md): a tree of Python source run in this process.

The host opens an ordinary engine session over an extension backend; this module is that
backend. When the host starts, after ``verify``, connect reads the tree once into memory, holds
what it read to the artifact's directory digest, and imports the tree's root ``__init__.py`` from
those bytes as a package of its own (``_ext_source_<digest prefix>``), so the tree's modules
import each other relatively (``from .handler import handle``) and never collide with another
tree's. The package's ``GUEST`` is the ``ext_io.guest.Guest`` the session serves.

Python has no boundary inside a process. A source guest has this process's access, imports the
libraries this process has (one copy each, shared with the host and every other guest), stays
loaded until the process ends, and cannot be stopped at its deadline: its handler must watch
``current_call().remaining()``, as a C ABI guest must. A tree is imported once per process;
every host of the same tree shares its ``GUEST``.

A call reports progress and calls its host as it would over standard input and output: the
backend is created with the engine's frames flag, and the link each call gets hands its
progress frames and reverse requests to the engine (``ext_pledge_host_backend_progress``,
``..._reverse_admit`` and ``..._reverse_run``), which checks them exactly as it checks a
process's. A reverse call's hooks run on the calling thread, inside the call.
"""

import ctypes
import hashlib
import importlib
import importlib.abc
import importlib.machinery
import os
import sys
import threading
import time

from ..guest import API_VERSION, MAX_FRAME_BYTES, Guest
from ..guest import frames
from ..guest._core import ProtocolError, decode_frame, encode_frame

ENTRY = "__init__.py"
MAX_SOURCE_BYTES = 16 << 20
MAX_SOURCE_FILES = 4096
_MAX_DEPTH = 64

_OK, _INVALID, _MISMATCH, _CLOSED, _IO, _NOMEM, _PROTOCOL = 0, 1, 3, 5, 7, 8, 16


class _Refused(Exception):
    def __init__(self, status, message):
        super().__init__(message)
        self.status = status


def read_tree(root, max_bytes=MAX_SOURCE_BYTES, max_files=MAX_SOURCE_FILES):
    """The regular files below ``root``, as {slash path: bytes}. Links, special files, names with
    line breaks and trees past the bounds are refused."""
    files = {}
    total = [0]

    def walk(directory, prefix, depth):
        if depth > _MAX_DEPTH:
            raise _Refused(_INVALID, "the tree is nested too deeply")
        with os.scandir(directory) as entries:
            for entry in entries:
                name = entry.name
                if "\n" in name or "\r" in name:
                    raise _Refused(_INVALID, "a name in the tree has a line break")
                path = prefix + name
                is_junction = getattr(entry, "is_junction", lambda: False)
                if entry.is_symlink() or is_junction():
                    raise _Refused(_INVALID, "the tree holds a link: " + path)
                if entry.is_dir(follow_symlinks=False):
                    walk(entry.path, path + "/", depth + 1)
                elif entry.is_file(follow_symlinks=False):
                    if len(files) >= max_files:
                        raise _Refused(_INVALID, "the tree has too many files")
                    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
                    fd = os.open(entry.path, flags)
                    with os.fdopen(fd, "rb") as f:
                        data = f.read(max_bytes - total[0] + 1)
                    total[0] += len(data)
                    if total[0] > max_bytes:
                        raise _Refused(_INVALID, "the tree is too large")
                    files[path] = data
                else:
                    raise _Refused(_INVALID, "the tree holds a special file: " + path)

    walk(root, "", 0)
    return files


def directory_digest(files):
    """The directory digest of a tree read by ``read_tree``: SHA-256 over one line
    ``./<path> <sha256 of the file>`` per file, in path order, as lowercase hex."""
    outer = hashlib.sha256()
    for path in sorted(files):
        try:
            name = path.encode("utf-8")
        except UnicodeEncodeError:
            raise _Refused(_INVALID, "a name in the tree is not UTF-8")
        outer.update(b"./" + name + b" " + hashlib.sha256(files[path]).hexdigest().encode("ascii") + b"\n")
    return outer.hexdigest()


class _Tree:
    """One imported tree: its package name and its files."""

    def __init__(self, digest, files):
        self.digest = digest
        self.package = "_ext_source_" + digest[:32]
        self.files = files


class _Finder(importlib.abc.MetaPathFinder, importlib.abc.Loader):
    """Imports the modules of the trees in ``_trees`` from their bytes, never from disk."""

    def find_spec(self, fullname, path=None, target=None):
        root = fullname.split(".", 1)[0]
        tree = _by_package.get(root)
        if tree is None:
            return None
        rest = fullname[len(root) + 1:].replace(".", "/") if fullname != root else ""
        candidates = [(rest + "/__init__.py", True), (rest + ".py", False)] if rest else [(ENTRY, True)]
        for file, package in candidates:
            if file in tree.files:
                spec = importlib.machinery.ModuleSpec(
                    fullname, self, origin="ext-source://%s/%s" % (tree.digest, file), is_package=package)
                spec.loader_state = (tree, file)
                return spec
        return None

    def create_module(self, spec):
        return None

    def exec_module(self, module):
        tree, file = module.__spec__.loader_state
        try:
            text = tree.files[file].decode("utf-8")
        except UnicodeDecodeError:
            raise ImportError("%s is not UTF-8 text" % file, name=module.__name__)
        code = compile(text, module.__spec__.origin, "exec", dont_inherit=True)
        exec(code, module.__dict__)


_lock = threading.Lock()
_by_package = {}  # package name -> _Tree
_finder = _Finder()


def _import(digest, files):
    """The GUEST of the tree, importing it the first time this process sees it."""
    with _lock:
        tree = _by_package.get("_ext_source_" + digest[:32])
        if tree is not None and tree.digest != digest:
            raise _Refused(_INVALID, "another tree has this tree's package name")
        if tree is None:
            if ENTRY not in files:
                raise _Refused(_INVALID, "the tree has no %s at its root" % ENTRY)
            tree = _Tree(digest, files)
            _by_package[tree.package] = tree
            if _finder not in sys.meta_path:
                sys.meta_path.insert(0, _finder)
    try:
        module = importlib.import_module(tree.package)
    except Exception as exc:  # noqa: BLE001 - the tree's own failure
        raise _Refused(_INVALID, "importing the tree failed: %s" % type(exc).__name__)
    guest = getattr(module, "GUEST", None)
    if not isinstance(guest, Guest):
        raise _Refused(_INVALID, "the tree's %s must set GUEST to an ext_io.guest Guest" % ENTRY)
    return guest


def _emit(emit, context, data):
    buf = (ctypes.c_uint8 * max(len(data), 1)).from_buffer_copy(data or b"\0")
    return emit(context, buf, len(data))


class _Buffer(ctypes.Structure):
    _fields_ = [("data", ctypes.POINTER(ctypes.c_uint8)), ("len", ctypes.c_size_t)]


class _EngineLink(frames.Link):
    """The link of one call of a source guest: its frames go to the engine, not to a stream.

    ``write`` takes the progress frames a Reporter sends; ``round_trip`` admits a reverse
    request and runs its hooks, on this thread, and returns the reverse_response the engine
    made. A frame the engine refuses as a protocol violation ends the session, as it would
    for a process."""

    def __init__(self, source):
        super().__init__(None, None)
        self._source = source

    def write(self, frame):
        src = self._source
        if src.closing or src.host is None:
            raise OSError("the session is closed")
        status = src.lib.ext_pledge_host_backend_progress(src.host, frame, len(frame), None)
        if status == _PROTOCOL:
            self._violated()
        if status:
            raise OSError("the engine refused the frame")

    def signal(self, name, version, operation, payload):
        # Any thread, between calls too: the lock keeps the host from being freed meanwhile.
        src = self._source
        with src.signaling:
            if src.closing or src.host is None:
                return
            src.signals += 1
            now = time.time()
            data = encode_frame({
                "frame": "reverse_request", "apiVersion": API_VERSION, "id": "s%d" % src.signals,
                "contract": {"name": name, "version": version}, "operation": operation,
                "deadline": frames._format_time(now + frames.SIGNAL_SECONDS), "payload": payload,
            })
            try:
                self.round_trip(data)
            except frames.FrameError:
                pass

    def round_trip(self, data):
        src = self._source
        if src.closing or src.host is None:
            return None
        lib = src.lib
        ticket = ctypes.c_void_p()
        answer = _Buffer()
        status = lib.ext_pledge_host_backend_reverse_admit(src.host, data, len(data), ctypes.byref(ticket),
                                                           ctypes.byref(answer))
        if status == _PROTOCOL:
            raise self._violated()
        if status:
            return None
        if ticket.value:
            # Admitted: the hooks run here, inside the call. The ticket is consumed either way.
            status = lib.ext_pledge_host_backend_reverse_run(src.host, ticket, None, ctypes.byref(answer))
            if status:
                return None
        try:
            return ctypes.string_at(answer.data, answer.len)
        finally:
            if answer.data:
                lib.ext_pledge_buffer_free(ctypes.byref(answer))


class Source:
    """The extension backend of one host: connect, invoke, close and release as C callbacks."""

    def __init__(self, directory, digest, max_bytes, max_files, connect_type, invoke_type, void_type):
        self.directory, self.digest = directory, digest
        self.max_bytes, self.max_files = max_bytes, max_files
        self.guest = None
        self.lib = None   # the engine and the host the link hands frames to (Engine.source sets them)
        self.host = None
        self.closing = False
        self.signaling = threading.Lock()
        self.signals = 0
        self.broken = False
        self.error = None  # why connect or invoke failed, for a host to report
        self.callbacks = (
            connect_type(self._connect), invoke_type(self._invoke), void_type(self._close), void_type(self._release),
        )

    def _connect(self, user, options, emit, context):
        try:
            if self.closing:
                return _CLOSED
            files = read_tree(self.directory, self.max_bytes, self.max_files)
            if directory_digest(files) != self.digest:
                return _MISMATCH
            self.guest = _import(self.digest, files)
            return _emit(emit, context, encode_frame(self.guest.handshake()))
        except _Refused as exc:
            self.error = str(exc)
            return exc.status
        except MemoryError:
            return _NOMEM
        except OSError as exc:
            self.error = str(exc)
            return _IO
        except BaseException as exc:  # never unwind into C
            self.error = repr(exc)
            return _INVALID

    def _invoke(self, user, request, n, options, emit, context):
        try:
            if self.closing or self.broken or self.guest is None:
                return _CLOSED
            link = _EngineLink(self)
            response = self.guest.invoke(decode_frame(ctypes.string_at(request, n)), link)
            if link.failure is not None:
                self.broken = True  # the engine refused a frame: the session ends, as serve would
                return _PROTOCOL
            frame = encode_frame(response)
            if len(frame) > MAX_FRAME_BYTES:
                frame = encode_frame({
                    "apiVersion": API_VERSION,
                    "id": response["id"],
                    "error": {"code": "response_too_large", "message": "response exceeds the frame limit"},
                })
            return _emit(emit, context, frame)
        except MemoryError:
            self.broken = True
            return _NOMEM
        except BaseException as exc:  # an envelope serve would end the stream on; never unwind into C
            self.error = repr(exc)
            self.broken = True
            return _PROTOCOL

    def _close(self, user):
        self.closing = True  # the call in flight runs to its end: Python cannot stop it
        with self.signaling:  # a stream's signal has left the engine
            pass

    def _release(self, user):
        self.guest = None
        self.host = None
