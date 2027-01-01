"""Event streams (``ext.stream/v2``, docs/adr-event-streams.md): streams of numbered items that
are kept until the host acknowledges them, so neither a slow host nor a lost answer loses one,
and that take input and a stop from the host.

    def open_(parameters):
        def work(stream):                       # runs on a thread of its own
            for line in tail(parameters["path"]):
                stream.write({"line": line})
        return work

    with guest.EventStreams(open_) as streams:
        router = guest.capability.Router().event_streams(streams)
        guest.serve_stdio("plugin.json", router)

The descriptor lists the contract's five operations (open, read, send, stop, close) and, under
``reverse``, ``ready`` of ``ext.stream.signal/v2``: the guest then tells the host at once when a
stream has something, and the host need not wait inside it.
"""
import collections
import json
import secrets
import threading
import time

from ._core import (
    MAX_MESSAGE_BYTES,
    ProtocolError,
    RemoteError,
    _IDENTIFIER,
    _match,
    decode_frame,
)

CONTRACT = ("ext.stream", "v2")
SIGNAL = ("ext.stream.signal", "v2")
OPERATIONS = ("open", "read", "send", "stop", "close")

MAX_ITEMS = 256
MAX_BATCH_BYTES = 1 << 20
MAX_WAIT_MS = 1000

_RUNNING, _DONE, _STOPPED, _FAILED = "running", "done", "stopped", "failed"


class StreamClosed(Exception):
    """The host closed the stream, or its work has ended: return from the work."""


class StreamStopped(Exception):
    """The host asked the work to stop, and no input is left. What the work still writes is read."""


class StreamFull(Exception):
    """The stream keeps as many items as it may, and the host acknowledged none in time."""


class StreamEmpty(Exception):
    """No input came in time."""


def _invalid():
    return RemoteError("invalid", "invalid stream request")


def _encoded(value):
    """The value as the host will read it, with its size as compact JSON. It is read inside four
    levels, those of a read's answer (payload, items, item, value), which count to the wire's 64."""
    try:
        data = json.dumps(value, separators=(",", ":"), ensure_ascii=False, allow_nan=False).encode("utf-8")
        if len(data) > MAX_BATCH_BYTES:
            raise ValueError("a stream value is at most 1 MiB of JSON")
        return decode_frame(b"[[[[%b]]]]" % data)[0][0][0][0], len(data)
    except (ProtocolError, RecursionError, UnicodeEncodeError, OverflowError) as exc:
        raise ValueError("not a value the wire can carry: %s" % exc)


def _number(payload, name, default=0):
    value = payload.get(name, default)
    if type(value) is not int or value < 0:  # bool is an int in Python but not a JSON number
        raise _invalid()
    return value


class _Queue:
    """Values with their total size."""

    def __init__(self):
        self.values = collections.deque()
        self.size = 0

    def __len__(self):
        return len(self.values)

    def add(self, entry):
        self.values.append(entry)
        self.size += entry[1]

    def take(self):
        entry = self.values.popleft()
        self.size -= entry[1]
        return entry[0]

    def fits(self, size, count, most):
        # The first always does, as one is bounded alone.
        return not self.values or (len(self.values) < count and self.size + size <= most)


class EventStream:
    """The work's side of one stream. Its methods may be called from any thread until the work
    returns."""

    def __init__(self, owner, id_, scope, call):
        self._owner = owner
        self.id = id_
        self._scope = scope
        self._changed = threading.Condition(owner._lock)
        self._link = call
        self._items = _Queue()  # what the host has not acknowledged
        self._last = 0          # the number of the newest item
        self._inputs = _Queue()
        self._input = 0         # the number of the newest input taken from the host
        self._state = _RUNNING
        self._error = None
        self._stopping = False
        self._closed = False
        self._hungry = False    # the host read to the end: the next change is worth a signal
        self._stops = []
        self._thread = None

    @property
    def stopping(self):
        """True once the host stopped or closed the stream."""
        return self._stopping

    def on_stop(self, function):
        """Calls ``function()`` once when the host stops or closes the stream (at once if it has),
        for work that waits in something else, such as a child process: ``on_stop(child.terminate)``.
        It runs on the thread that serves the host, so it must return promptly."""
        with self._owner._lock:
            if not self._stopping:
                self._stops.append(function)
                return
        function()

    def write(self, value, timeout=None):
        """Adds one item: any JSON value of at most 1 MiB.

        While the stream keeps as many items as it may, this waits for the host to acknowledge
        some, so the work slows to the host's pace; after ``timeout`` seconds (None: as long as it
        takes) it raises StreamFull with nothing added. A stopped stream may still be written to.
        StreamClosed says that nobody will read it: the work should return."""
        entry = _encoded(value)
        owner = self._owner
        until = None if timeout is None else time.monotonic() + timeout
        with owner._lock:
            while True:
                if self._closed or self._state != _RUNNING:
                    raise StreamClosed("the stream is closed")
                if self._items.fits(entry[1], owner._max_items, owner._max_bytes):
                    break
                if not self._wait(until):
                    raise StreamFull("the host has not acknowledged the stream's items")
            self._items.add(entry)
            self._last += 1
            signal = self._news()
        if signal:
            owner._signal(self)

    def input(self, timeout=None):
        """Takes the next value the host sent, waiting ``timeout`` seconds for one (None: as long as
        it takes). Raises StreamEmpty when none came, StreamStopped when none is left and the host
        asked the work to stop, and StreamClosed after a close."""
        until = None if timeout is None else time.monotonic() + timeout
        with self._owner._lock:
            while True:
                if self._closed:
                    raise StreamClosed("the stream is closed")
                if self._inputs:
                    return self._inputs.take()
                if self._stopping:
                    raise StreamStopped("the host stopped the stream")
                if not self._wait(until):
                    raise StreamEmpty("no input")

    # The rest is the owner's, called under its lock.

    def _wait(self, until):
        left = None if until is None else until - time.monotonic()
        if left is not None and left <= 0:
            return False
        self._changed.wait(left)
        return True

    def _forgotten(self):
        return self._last - len(self._items)

    def _news(self):
        self._changed.notify_all()
        signal = self._hungry and not self._closed
        self._hungry = False
        return signal

    def _stop(self):
        """Returns the functions to call once the lock is released."""
        stops, self._stops = self._stops, []
        self._stopping = True
        self._changed.notify_all()
        return stops

    def _finish(self, state, error):
        with self._owner._lock:
            self._state, self._error = state, error
            self._stops = []
            signal = self._news()
        if signal:
            self._owner._signal(self)


class EventStreams:
    """A guest's event streams. ``open_(parameters)`` checks what the host asked for and returns the
    work, a function of the :class:`EventStream` that runs on a thread of its own. What it raises
    as RemoteError reaches the host.

    A stream ends when its work returns: ``done``, or ``stopped`` if the host asked. When the work
    raises RemoteError it is ``failed`` with that code and message; any other exception is reported
    only as ``failed``, since its text may be private.

    ``capacity`` is the streams open at once (a finished one counts until the host closes it),
    ``max_items`` and ``max_inputs`` what one keeps, ``max_bytes`` the bytes of each, and
    ``lifetime`` what the streams outlive: ``session``, ``process`` (the guest can be reached again)
    or ``durable``. ``scope(call)`` gives the subject a call acts for, from what the host vouches
    for; only the scope that opened a stream reaches it. Without one, every call is the one host's.

    ``restore(id, after)`` is how a ``durable`` stream goes on in a guest that was started again. It
    is called when the host reads a stream this guest does not have, and returns its work, whose first
    ``write`` is item ``after + 1``: the work writes again what it kept after that one, and then goes
    on. It raises RemoteError ``not_found`` for an id it does not know, and ``invalid`` for an
    ``after`` beyond the last item it kept. The work finds the id to keep its items under in
    ``stream.id``, and keeps an item before it writes it. Return ``(work, input)`` for a stream that
    had taken ``input`` values from the host. With a ``scope``, ``restore`` is also what decides
    whether the call being handled may have the stream.

    ``forget(id)`` is called after the host closed a stream, one this guest does not have included:
    what was kept for it can be deleted, so that ``restore`` does not know it any more. A guest that
    ends does not call it.

    Close the set when the guest is done, or use it in a ``with`` block: that stops the work."""

    def __init__(self, open_, capacity=16, max_items=1024, max_inputs=64, max_bytes=4 << 20, lifetime="session",
                 scope=None, restore=None, forget=None):
        if not callable(open_):
            raise TypeError("open_ is required")
        if not 1 <= capacity <= 1024 or max_items < 1 or max_inputs < 1 or max_bytes < MAX_BATCH_BYTES:
            raise ValueError("the bounds are out of range")
        if lifetime not in ("session", "process", "durable"):
            raise ValueError("lifetime is session, process or durable")
        if restore is not None and (not callable(restore) or lifetime != "durable"):
            raise ValueError("restore is a function, for durable streams")
        if forget is not None and not callable(forget):
            raise TypeError("forget is a function")
        self._open, self._capacity, self._lifetime, self._scope = open_, capacity, lifetime, scope
        self._restore, self._forget = restore, forget
        self._max_items, self._max_inputs, self._max_bytes = max_items, max_inputs, max_bytes
        self._lock = threading.RLock()
        self._streams = {}
        self._opening = 0
        self._closed = False
        self._threads = set()

    def __call__(self, operation, payload):
        """Answers one operation of the contract for the call being handled."""
        from .guest import current_call

        call = current_call()
        scope = self._scope(call) if self._scope else "host"
        if not isinstance(scope, str) or not scope:
            raise RemoteError("denied", "stream access denied")
        return self._answer(operation, payload, scope, call._link if call else None)

    def _answer(self, operation, payload, scope, link):
        allowed = {"open": ("parameters",), "read": ("id", "after", "ack", "limit", "wait_ms"),
                   "send": ("id", "input", "value"), "stop": ("id",), "close": ("id",)}.get(operation)
        if allowed is None:
            raise RemoteError("unsupported", "operation is not implemented")
        if not isinstance(payload, dict) or set(payload) - set(allowed):
            raise _invalid()
        if operation == "open":
            return self._start(payload, scope, link)
        if operation == "read":
            return self._read(payload, scope, link)
        if operation == "send":
            return self._send(payload, scope, link)
        return self._end(payload, scope, link, operation == "close")

    def _start(self, payload, scope, link):
        if "parameters" not in payload:
            raise _invalid()
        stream = self._begin(lambda: self._open(payload["parameters"]), secrets.token_hex(24), 0, scope, link)
        return {"id": stream.id, "lifetime": self._lifetime}

    def _begin(self, prepare, id_, after, scope, link):
        with self._lock:
            if self._closed:
                raise RemoteError("closed", "the guest is closing")
            if len(self._streams) + self._opening >= self._capacity:
                raise RemoteError("busy", "too many streams are open")
            self._opening += 1
        stream, taken = None, 0
        try:
            work = prepare()
            if self._restore and isinstance(work, tuple):
                work, taken = work
            if not callable(work):
                raise TypeError("open_ and restore must return the stream's work")
            stream = EventStream(self, id_, scope, link)
            stream._last, stream._input = after, taken
            stream._thread = threading.Thread(target=self._run, args=(stream, work), name="ext-stream", daemon=True)
        finally:
            with self._lock:
                self._opening -= 1
                if stream is not None and not self._closed:
                    self._streams[stream.id] = stream
                    self._threads.add(stream._thread)
                    stream._thread.start()
        if stream._thread.ident is None:
            raise RemoteError("closed", "the guest is closing")
        return stream

    def _run(self, stream, work):
        try:
            state, error = _DONE, None
            try:
                work(stream)
                if stream._stopping:
                    state = _STOPPED
            except StreamStopped:
                state = _STOPPED
            except StreamClosed:
                state = _STOPPED  # nobody reads it
            except RemoteError as exc:
                state, error = _FAILED, _public(exc)
            except BaseException:  # noqa: BLE001 - the work's boundary
                state, error = _FAILED, {"code": "failed", "message": "the stream's work failed"}
            stream._finish(state, error)
        finally:
            with self._lock:
                self._threads.discard(threading.current_thread())

    def _find(self, payload, scope, link):
        id_ = payload.get("id")
        if not isinstance(id_, str) or not 1 <= len(id_) <= 64:
            raise _invalid()
        stream = self._streams.get(id_)
        if stream is None:
            raise RemoteError("not_found", "no such stream")
        if stream._scope != scope:
            raise RemoteError("denied", "stream access denied")
        if link is not None:
            stream._link = link  # the session that asks is the one to signal
        return stream

    def _read(self, payload, scope, link):
        after, ack = _number(payload, "after"), _number(payload, "ack")
        limit, wait_ms = _number(payload, "limit"), _number(payload, "wait_ms")
        if ack > after or not 1 <= limit <= MAX_ITEMS or wait_ms > MAX_WAIT_MS:
            raise _invalid()
        id_ = payload.get("id")
        if self._restore and isinstance(id_, str) and 1 <= len(id_) <= 64 and id_ not in self._streams:
            self._begin(lambda: self._restore(id_, after), id_, after, scope, link)
        until = time.monotonic() + wait_ms / 1000.0
        stale = RemoteError("stale", "the position was acknowledged and forgotten")
        with self._lock:
            stream = self._find(payload, scope, link)
            if after > stream._last:
                raise _invalid()
            if after < stream._forgotten():
                raise stale
            if ack > stream._forgotten():
                while ack > stream._forgotten():
                    stream._items.take()
                stream._changed.notify_all()  # the work may be waiting for the room
            while stream._last <= after and stream._state == _RUNNING and stream._wait(until):
                if stream._closed:
                    raise RemoteError("not_found", "no such stream")
            if after < stream._forgotten():
                raise stale
            items, size, skip = [], 0, after - stream._forgotten()
            for value, n in _from(stream._items.values, skip):
                if len(items) == limit or (items and size + n > MAX_BATCH_BYTES):
                    break
                size += n
                items.append({"seq": after + len(items) + 1, "value": value})
            batch = {"items": items, "state": _RUNNING}
            if after + len(items) == stream._last:
                batch["state"] = stream._state
                if stream._error is not None:
                    batch["error"] = stream._error
                stream._hungry = stream._state == _RUNNING
            return batch

    def _send(self, payload, scope, link):
        number = _number(payload, "input")
        if number < 1 or "value" not in payload:
            raise _invalid()
        try:
            entry = _encoded(payload["value"])
        except ValueError:
            raise _invalid()
        with self._lock:
            stream = self._find(payload, scope, link)
            if number <= stream._input:
                return {}  # taken already: its answer was lost
            if number != stream._input + 1:
                raise _invalid()
            if stream._state != _RUNNING:
                raise RemoteError("stale", "the work has ended")
            if not stream._inputs.fits(entry[1], self._max_inputs, self._max_bytes):
                raise RemoteError("busy", "the stream's input is full")
            stream._inputs.add(entry)
            stream._input = number
            stream._changed.notify_all()
        return {}

    def _end(self, payload, scope, link, close):
        with self._lock:
            stops = []
            try:
                stream = self._find(payload, scope, link)
                stops = self._retire(stream) if close else stream._stop()
            except RemoteError as exc:
                if not close or exc.code != "not_found":
                    raise  # closing twice is not an error
        _call_all(stops)
        if close and self._forget:
            self._forget(payload["id"])
        return {}

    def _retire(self, stream):
        self._streams.pop(stream.id, None)
        stream._closed = True
        return stream._stop()

    def close(self, timeout=5.0):
        """Closes every stream, refuses new ones, and waits up to ``timeout`` seconds for the work to
        end. Returns whether it did; what is left runs on daemon threads."""
        with self._lock:
            self._closed = True
            stops = []
            for stream in list(self._streams.values()):
                stops += self._retire(stream)
            threads = list(self._threads)
        _call_all(stops)
        until = time.monotonic() + timeout
        for thread in threads:
            if thread is not threading.current_thread():
                thread.join(max(0.0, until - time.monotonic()))
        return not any(t.is_alive() for t in threads if t is not threading.current_thread())

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
        return False

    def _signal(self, stream):
        """A hint: when it is lost, the host asks on its timer."""
        link = stream._link
        if link is not None:
            link.signal(SIGNAL[0], SIGNAL[1], "ready", {"id": stream.id})


def _from(values, skip):
    it = iter(values)
    for _ in range(skip):
        next(it)
    return it


def _call_all(functions):
    for function in functions:
        try:
            function()
        except Exception:  # noqa: BLE001 - the work's own; the stop still counts
            pass


def _public(exc):
    """A RemoteError the wire can carry, or the generic failure."""
    wire = exc.to_wire()
    message = wire.get("message")
    try:
        ok = _match(_IDENTIFIER, wire.get("code")) and len(message.encode("utf-8")) <= MAX_MESSAGE_BYTES
    except (AttributeError, UnicodeEncodeError):
        ok = False
    return wire if ok else {"code": "failed", "message": "the stream's work failed"}
