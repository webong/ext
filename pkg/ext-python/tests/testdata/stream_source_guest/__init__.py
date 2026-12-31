"""A guest with event streams, as a python-source tree and, run by tests/stream_guest.py, as a
process: a stream writes the numbers from 1 to ``count``, then echoes its input until it is
stopped, and then writes "bye"."""
from ext_io import guest

DESCRIPTOR = {
    "apiVersion": "ext.io.pc/v1",
    "identity": {"id": "example/streams", "revision": "r1"},
    "contracts": [{"name": "ext.stream", "version": "v2",
                   "operations": [{"name": n} for n in ("open", "read", "send", "stop", "close")]}],
    "reverse": [{"name": "ext.stream.signal", "version": "v2", "operations": [{"name": "ready"}]}],
}


def open_(parameters):
    if not isinstance(parameters, dict) or not isinstance(parameters.get("count"), int):
        raise guest.RemoteError("invalid", "count is a number")

    def work(stream):
        for i in range(1, parameters["count"] + 1):
            stream.write(i)
        try:
            while True:
                stream.write(stream.input())
        except guest.StreamStopped:
            stream.write("bye")

    return work


STREAMS = guest.EventStreams(open_, capacity=4, max_items=50, lifetime="process")
GUEST = guest.Guest(DESCRIPTOR, guest.capability.Router().event_streams(STREAMS))
