"""The host's side of one event stream (``ext.stream/v2``, docs/adr-event-streams.md), on the
engine's stream object: the engine keeps the position, checks that no item is missing and waits
for the guest's signals."""
import ctypes
import json
import threading
import time
from collections import namedtuple

from ..guest import RemoteError

Item = namedtuple("Item", "seq value")
#: What a read returns. ``state`` is ``running``, ``done``, ``stopped`` or ``failed`` (with
#: ``error``, a RemoteError); the last three come with or after the last item.
Batch = namedtuple("Batch", "items state error")
#: What to keep to read a stream on later (``Host.resume_stream``). A host that stores items keeps
#: the number of the last one it stored as ``after``, not the last one read.
Position = namedtuple("Position", "id lifetime after input")

_CLOSED, _NOT_FOUND = 5, 10


def _remote(error):
    return RemoteError(error["code"], error["message"], error.get("retryAfterMilliseconds"))


def bind(lib):
    P, S, I = ctypes.POINTER, ctypes.c_size_t, ctypes.c_int32
    lib.ext_pledge_host_open_stream.argtypes = [ctypes.c_void_p, ctypes.c_char_p, S, P(ctypes.c_uint64)]
    lib.ext_pledge_host_open_stream.restype = I
    lib.ext_pledge_call.argtypes = [ctypes.c_uint64, ctypes.c_char_p, ctypes.c_char_p, S, P(ctypes.c_void_p), P(S)]
    lib.ext_pledge_call.restype = I
    lib.ext_pledge_close.argtypes = [ctypes.c_uint64]
    lib.ext_pledge_close.restype = I
    lib.ext_pledge_free.argtypes = [ctypes.c_void_p]
    lib.ext_pledge_free.restype = None


class Stream:
    """One stream of a guest: ``Host.open_stream`` or ``Host.resume_stream``.

    Its methods may be called from several threads: a ``send`` or ``stop`` goes through while a
    ``read`` waits. They raise HostError, with ``status`` ``not_found`` when the stream did not
    survive and ``closed`` once the session has ended. ``close`` has the guest forget the stream;
    ``detach`` (and leaving a ``with`` block) only releases it here."""

    def __init__(self, host, config, error):
        self._host, self._lib, self._error = host, host._lib, error
        bind(self._lib)
        data = json.dumps(config, separators=(",", ":"), ensure_ascii=False, allow_nan=False).encode("utf-8")
        handle = ctypes.c_uint64()
        status = self._lib.ext_pledge_host_open_stream(host._live(), data, len(data), ctypes.byref(handle))
        if status:
            raise error(status, "stream")
        self._handle = handle.value
        self._idle = threading.Condition()
        self._running = 0
        host._streams.add(self)
        try:
            refused = self._call("start").get("error")
            if refused is not None:
                raise _remote(refused)
        except BaseException:
            self.detach()
            raise

    def _call(self, operation, **fields):
        with self._idle:
            if self._handle is None:
                raise self._error(_CLOSED, "stream " + operation)
            self._running += 1
        try:
            data = json.dumps(fields, separators=(",", ":"), ensure_ascii=False, allow_nan=False).encode("utf-8")
            out, size = ctypes.c_void_p(), ctypes.c_size_t()
            status = self._lib.ext_pledge_call(self._handle, operation.encode("ascii"), data, len(data),
                                               ctypes.byref(out), ctypes.byref(size))
            try:
                if status:
                    raise self._error(status, "stream " + operation)
                return json.loads(ctypes.string_at(out, size.value))
            finally:
                self._lib.ext_pledge_free(out)
        finally:
            with self._idle:
                self._running -= 1
                self._idle.notify_all()

    def read(self, timeout=None, limit=256):
        """The items after the last ones read, at most ``limit``, once there are any or the stream
        has ended; a Batch with no items and state ``running`` after ``timeout`` seconds (None: as
        long as it takes). After a failure the same read gets the same items."""
        until = None if timeout is None else time.monotonic() + timeout
        while True:
            # A second at a time, so that Python can handle an interrupt.
            left = 1.0 if until is None else min(1.0, max(0.0, until - time.monotonic()))
            answer = self._call("read", timeout_ms=int(left * 1000), limit=limit)
            error = answer.get("error")
            if error is not None:
                error = _remote(error)
            batch = Batch([Item(i["seq"], i["value"]) for i in answer["items"]], answer["state"], error)
            if batch.items or batch.state != "running" or (until is not None and time.monotonic() >= until):
                return batch

    def ack(self, seq):
        """Every item up to ``seq`` is stored, so the guest may forget them; it is told with the next
        read. The guest stops producing once it keeps as many items as it allows, so a host that
        never acknowledges stalls the work."""
        self._call("ack", seq=seq)

    def __iter__(self):
        """Each Item, to the end of the stream. One is acknowledged when the next is asked for, so
        store it in the loop. A failed stream raises its RemoteError after its last item."""
        while True:
            batch = self.read()
            for item in batch.items:
                yield item
                self.ack(item.seq)
            if batch.state == "failed":
                raise batch.error
            if batch.state != "running":
                return

    def send(self, value):
        """Gives the work one input, any JSON value. HostError ``capacity``: the guest's queue is
        full; ``sequence``: the work has ended. After any other failure, sending the same value
        again has no second effect."""
        self._call("send", value=value)

    def stop(self):
        """Asks the work to end; what it still produces is read as before."""
        self._call("stop")

    @property
    def position(self):
        at = self._call("position")
        return Position(at["id"], at["lifetime"], at["after"], at["input"])

    def close(self):
        """Has the guest forget the stream, stopping its work, and releases it here."""
        try:
            self._call("close")
        finally:
            self.detach()

    def detach(self):
        """Releases the stream here and leaves it in the guest. A read that waits ends with
        ``closed``, and is waited for."""
        with self._idle:
            handle, self._handle = self._handle, None
        if handle is not None:
            self._lib.ext_pledge_close(handle)
        with self._idle:
            while self._running:
                self._idle.wait()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.detach()
        return False
