"""The guest's event streams (ext_io.guest.EventStreams): the shared cases every implementation
runs (lib/pledge/testdata/v1/stream-cases.json), and the signals a guest sends over a connection."""
import io
import json
import os
import queue
import sys
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
from ext_io import guest  # noqa: E402
from ext_io.guest import event_streams, frames  # noqa: E402

CASES = os.path.join(HERE, "..", "..", "..", "lib", "pledge", "testdata", "v1", "stream-cases.json")
IDENT = {"id": "example/streams", "revision": "r1"}
DESC = {
    "apiVersion": "ext.io.pc/v1", "identity": IDENT,
    "contracts": [{"name": "ext.stream", "version": "v2", "operations": [{"name": n} for n in event_streams.OPERATIONS]}],
    "reverse": [{"name": "ext.stream.signal", "version": "v2", "operations": [{"name": "ready"}]}],
}


class Driven:
    """A stream whose work does what the test says."""

    def __init__(self, stream):
        self.stream = stream
        self.end = queue.Queue()

    def finish(self, error):
        self.end.put(error)
        deadline = time.monotonic() + 5
        while self.stream._state == "running" and time.monotonic() < deadline:
            time.sleep(0.001)

    def run(self):
        error = self.end.get()
        if error is not None:
            raise guest.RemoteError(error["code"], error["message"])


def fill(value, ids):
    if isinstance(value, dict):
        return {k: fill(v, ids) for k, v in value.items()}
    return ids.get(value, value) if isinstance(value, str) else value


class SharedCasesTest(unittest.TestCase):
    def test_shared_cases(self):
        with open(CASES, encoding="utf-8") as f:
            cases = json.load(f)["cases"]
        self.assertTrue(cases)
        for case in cases:
            with self.subTest(case=case["name"]):
                self.run_case(case)

    def run_case(self, case):
        opened = queue.Queue()
        signals = []
        every = []

        def open_(parameters):
            def work(stream):
                driven = Driven(stream)
                every.append(driven)
                opened.put(driven)
                driven.run()

            return work

        options = {"capacity": 8}
        options.update(case.get("options", {}))
        streams = guest.EventStreams(open_, **options)
        streams._signal = lambda stream: signals.append(stream.id)
        ids, driven = {}, {}
        for i, step in enumerate(case["steps"]):
            where = "step %d: %s" % (i, json.dumps(step))
            to = driven.get(step.get("stream"))
            if "call" in step:
                try:
                    answer = streams._answer(step["call"], fill(step["payload"], ids), step.get("scope", "host"), None)
                except guest.RemoteError as exc:
                    self.assertEqual(exc.code, step.get("error"), where)
                    continue
                self.assertNotIn("error", step, where)
                if step["call"] == "open":
                    name = step.get("as")
                    driven[name] = opened.get(timeout=5)
                    ids["$" + (name or "id")] = answer.pop("id")
                self.assertEqual(answer, step["response"], where)
            elif "write" in step:
                want = guest.StreamFull if step.get("full") else guest.StreamClosed if step.get("closed") else None
                if want:
                    with self.assertRaises(want, msg=where):
                        to.stream.write(step["write"], timeout=0)
                else:
                    to.stream.write(step["write"], timeout=0)
            elif "finish" in step:
                to.finish(step["finish"])
            elif "input" in step:
                self.assertEqual(to.stream.input(timeout=0), step["input"], where)
            elif "input_empty" in step:
                with self.assertRaises((guest.StreamEmpty, guest.StreamStopped, guest.StreamClosed), msg=where):
                    to.stream.input(timeout=0)
            elif "stopping" in step:
                self.assertEqual(to.stream.stopping, step["stopping"], where)
            elif "ready" in step:
                deadline = time.monotonic() + 1  # a finish signals just after its state shows
                while len(signals) != step["ready"] and time.monotonic() < deadline:
                    time.sleep(0.001)
                self.assertEqual(len(signals), step["ready"], where)
                del signals[:]
            else:
                self.fail("an unknown " + where)
        for d in every:
            d.end.put(None)
        self.assertTrue(streams.close())


class WorkTest(unittest.TestCase):
    def read(self, streams, id_, after=0, ack=0, limit=256):
        return streams._answer("read", {"id": id_, "after": after, "ack": ack, "limit": limit, "wait_ms": 1000}, "host", None)

    def test_a_writer_waits_for_the_host(self):
        def open_(count):
            def work(stream):
                for i in range(1, count + 1):
                    stream.write(i)

            return work

        with guest.EventStreams(open_, max_items=10) as streams:
            id_ = streams._answer("open", {"parameters": 2000}, "host", None)["id"]
            seen, state = [], "running"
            while state == "running":
                batch = self.read(streams, id_, len(seen), len(seen), 7)
                seen += [i["value"] for i in batch["items"]]
                self.assertLessEqual(len(batch["items"]), 7)
                state = batch["state"]
            self.assertEqual((seen, state), (list(range(1, 2001)), "done"))

    def test_a_stop_wakes_the_work(self):
        stopped = []

        def open_(_):
            def work(stream):
                stream.on_stop(lambda: stopped.append(True))
                try:
                    stream.input()
                except guest.StreamStopped:
                    stream.write("bye")
                    raise

            return work

        with guest.EventStreams(open_) as streams:
            id_ = streams._answer("open", {"parameters": None}, "host", None)["id"]
            streams._answer("stop", {"id": id_}, "host", None)
            batch = self.read(streams, id_)
            if batch["state"] == "running":
                batch["state"] = self.read(streams, id_, 1)["state"]
            self.assertEqual((batch["items"], batch["state"], stopped), ([{"seq": 1, "value": "bye"}], "stopped", [True]))

    def test_a_close_ends_a_write_that_waits(self):
        left = queue.Queue()

        def open_(_):
            def work(stream):
                stream.write(1)
                try:
                    stream.write(2)
                except guest.StreamClosed:
                    left.put("closed")

            return work

        streams = guest.EventStreams(open_, max_items=1)
        id_ = streams._answer("open", {"parameters": None}, "host", None)["id"]
        self.assertEqual(len(self.read(streams, id_)["items"]), 1)
        streams._answer("stop", {"id": id_}, "host", None)  # a stop alone does not
        with self.assertRaises(queue.Empty):
            left.get(timeout=0.05)
        streams._answer("close", {"id": id_}, "host", None)
        self.assertEqual(left.get(timeout=5), "closed")
        self.assertTrue(streams.close())

    def test_what_the_host_sees_of_a_failure(self):
        for error, code in ((KeyError("password is hunter2"), "failed"), (guest.RemoteError("exit_1", "it broke"), "exit_1")):
            def open_(_, error=error):
                def work(stream):
                    raise error

                return work

            with guest.EventStreams(open_) as streams:
                id_ = streams._answer("open", {"parameters": None}, "host", None)["id"]
                batch = self.read(streams, id_)
                self.assertEqual((batch["state"], batch["error"]["code"]), ("failed", code))
                self.assertNotIn("hunter2", json.dumps(batch))

    def test_values(self):
        def open_(_):
            return lambda stream: stream.input()

        streams = guest.EventStreams(open_)
        id_ = streams._answer("open", {"parameters": None}, "host", None)["id"]
        stream = streams._streams[id_]
        deep = 0
        for _ in range(60):  # as deep as an answer can carry
            deep = [deep]
        for bad in (float("nan"), "\ud800", {1, 2}, "x" * (1 << 20), [deep]):
            with self.assertRaises((ValueError, TypeError)):
                stream.write(bad)
        value = {"text": "h\u00e9llo"}
        stream.write(value)
        value["text"] = "changed"
        stream.write(deep)
        self.assertEqual(self.read(streams, id_)["items"],
                         [{"seq": 1, "value": {"text": "h\u00e9llo"}}, {"seq": 2, "value": deep}])
        self.assertTrue(streams.close())


class DurableTest(unittest.TestCase):
    """A stream whose guest was started again: a second EventStreams over what the first kept."""

    def setUp(self):
        self.kept = {}

    def guest(self):
        def work(id_, after):
            def run(stream):
                items = self.kept.setdefault(stream.id, [])
                for value in items[after:]:
                    stream.write(value)
                while len(items) < 5:
                    if stream.stopping:
                        return
                    items.append(len(items) + 1)
                    stream.write(items[-1])
                    if len(items) == 3 and not after:
                        stream.input()  # the first guest gets no further
            return run

        def restore(id_, after):
            if id_ not in self.kept:
                raise guest.RemoteError("not_found", "no such stream")
            if after > len(self.kept[id_]):
                raise guest.RemoteError("invalid", "no such position")
            return work(id_, after), 2

        streams = guest.EventStreams(lambda _: work(None, 0), lifetime="durable", restore=restore, forget=lambda id_: self.kept.pop(id_, None))
        self.addCleanup(streams.close)
        return streams

    def read(self, streams, id_, after, until):
        got = []
        while True:
            at = after + len(got)
            batch = streams._answer("read", {"id": id_, "after": at, "ack": at, "limit": 256, "wait_ms": 1000}, "host", None)
            got += [(i["seq"], i["value"]) for i in batch["items"]]
            if batch["state"] != "running" or len(got) >= until:
                return got, batch["state"]

    def refused(self, code, streams, operation, payload):
        with self.assertRaises(guest.RemoteError) as caught:
            streams._answer(operation, payload, "host", None)
        self.assertEqual(caught.exception.code, code)

    def test_a_stream_goes_on_in_another_guest(self):
        first = self.guest()
        opened = first._answer("open", {"parameters": None}, "host", None)
        self.assertEqual(opened["lifetime"], "durable")
        id_ = opened["id"]
        self.assertEqual(self.read(first, id_, 0, 3)[0], [(1, 1), (2, 2), (3, 3)])
        first.close()
        self.assertIn(id_, self.kept, "a guest that ends forgets nothing")

        second = self.guest()
        read = {"id": id_, "after": 9, "limit": 1}
        self.refused("invalid", second, "read", read)
        self.refused("not_found", second, "read", dict(read, id="another"))
        self.assertEqual(self.read(second, id_, 2, 9), ([(3, 3), (4, 4), (5, 5)], "done"))
        self.refused("stale", second, "send", {"id": id_, "input": 3, "value": 1})  # input goes on from 2
        self.refused("stale", second, "read", dict(read, after=1))
        second._answer("close", {"id": id_}, "host", None)
        self.assertEqual(self.kept, {})
        self.refused("not_found", second, "read", dict(read, after=0))

    def test_closing_a_stream_the_guest_does_not_have(self):
        self.kept["old"] = [1]
        self.guest()._answer("close", {"id": "old"}, "host", None)
        self.assertEqual(self.kept, {})

    def test_restore_is_for_durable_streams(self):
        with self.assertRaises(ValueError):
            guest.EventStreams(lambda _: None, restore=lambda id_, after: None)


class SignalTest(unittest.TestCase):
    """Signals share the connection with calls: their answers never reach a handler."""

    def request(self, id_, operation, payload):
        return {"apiVersion": "ext.io.pc/v1", "id": id_, "plugin": IDENT, "contract": {"name": "ext.stream", "version": "v2"},
                "operation": operation, "deadline": "2999-01-01T00:00:00Z", "payload": payload}

    def test_a_signal_over_stdio(self):
        def open_(_):
            def work(stream):
                stream.write(stream.input())

            return work

        ins, outs = os.pipe(), os.pipe()
        to, stdin = os.fdopen(ins[1], "wb", buffering=0), os.fdopen(ins[0], "rb")
        out, stdout = os.fdopen(outs[0], "rb"), os.fdopen(outs[1], "wb", buffering=0)
        streams = guest.EventStreams(open_)
        g = guest.Guest(DESC, guest.capability.Router().event_streams(streams))
        server = threading.Thread(target=guest.serve, args=(g, stdin, stdout), daemon=True)
        server.start()

        def send(frame):
            to.write(json.dumps(frame).encode() + b"\n")

        def receive():
            return json.loads(out.readline())

        send({"apiVersion": "ext.io.pc/v1", "id": "hello", "operation": "session.hello", "deadline": "2999-01-01T00:00:00Z"})
        receive()
        send(self.request("1", "open", {"parameters": None}))
        id_ = receive()["payload"]["id"]
        send(self.request("2", "read", {"id": id_, "limit": 5}))
        self.assertEqual(receive()["payload"], {"items": [], "state": "running"})
        send(self.request("3", "send", {"id": id_, "input": 1, "value": "x"}))
        first, second = receive(), receive()  # the answer and the signal, in either order
        signal = first if "frame" in first else second
        frames.validate_reverse_request(signal)
        self.assertEqual((signal["contract"]["name"], signal["operation"], signal["payload"]), ("ext.stream.signal", "ready", {"id": id_}))
        send({"frame": "reverse_response", "apiVersion": "ext.io.pc/v1", "id": signal["id"], "payload": {}})
        send(self.request("4", "read", {"id": id_, "limit": 5}))
        self.assertEqual(receive()["payload"]["items"], [{"seq": 1, "value": "x"}])
        # An answer to nothing the guest sent still ends the session.
        with self.assertRaises(guest.ProtocolError):
            guest.serve(g, io.BytesIO(json.dumps({"apiVersion": "ext.io.pc/v1", "id": "hello", "operation": "session.hello",
                                                  "deadline": "2999-01-01T00:00:00Z"}).encode() + b"\n"
                                      + b'{"frame":"reverse_response","apiVersion":"ext.io.pc/v1","id":"g9","payload":{}}\n'), io.BytesIO())
        to.close()
        server.join(5)
        self.assertFalse(server.is_alive())
        for f in (stdin, stdout, out):
            f.close()
        self.assertTrue(streams.close())


if __name__ == "__main__":
    unittest.main()
