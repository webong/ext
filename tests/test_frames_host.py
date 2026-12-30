"""Progress events and reverse calls through ext_io.host, on the frames conformance guest
(lib/pledge/testdata/v1/frames-descriptor.json) twice: as a process (tests/frames_guest.py) and
as a python-source guest (tests/testdata/frames_source_guest). The cases are those of the Go
frames suite (pkg/ext-go/engine/plugin/plugintest/frames.go) that a guest which reads inline
answers. It needs the engine's shared library (EXT_HOST_LIBRARY); scripts/host-cases.sh runs it."""
import json
import os
import sys
import threading
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))

from test_host import engine, fixture  # noqa: E402

CONTRACT = {"name": "ext.frames", "version": "v1"}
TREE = os.path.join(HERE, "testdata", "frames_source_guest")
PROCESS = os.path.join(HERE, "frames_guest.py")


class Services:
    """The host side of host.svc v1, as the Go suite serves it."""

    def __init__(self, host):
        self.host = host
        self.authorized = []
        self.handled = []
        self.threads = set()

    def authorize(self, call):
        self.authorized.append(call.request)
        return call.request["operation"] != "secret"

    def handle(self, call):
        self.handled.append(call.request)
        self.threads.add(threading.get_ident())
        op = call.request["operation"]
        if op == "sign":
            return "signed"
        if op == "empty":
            return None
        if op == "errok":
            raise self.host.RemoteError("policy", "refused for you", retry_after_ms=5)
        if op == "errretryok":
            raise self.host.RemoteError("policy", "x", retry_after_ms=31536000000)
        if op == "big":
            return "0123456789" * 7
        raise RuntimeError("boom")


class FramesSuite:
    """The cases; a subclass says how to open the guest."""

    def setUp(self):
        self.mod, self.eng = engine()
        self.descriptor = fixture("frames-descriptor.json")

    def open(self, services=True):
        h = self.make()
        self.addCleanup(h.destroy)
        s = Services(self.mod)
        if services:
            h.serve(s.authorize, s.handle, timeout=5.0, max_payload_bytes=64)
        h.start(5.0)
        return h, s

    def run_op(self, h, op, payload=None, events=None, **rate):
        if events is None:
            return h.call(CONTRACT, op, payload, 5.0)
        return h.call(CONTRACT, op, payload, 5.0, progress=events.append, **rate)

    def test_progress_events_in_order(self):
        h, _ = self.open()
        events = []
        self.assertEqual(self.run_op(h, "stream", events=events), {"done": True})
        self.assertEqual(events, [
            {"kind": "progress", "completed": 1, "total": 3},
            {"kind": "log", "stream": "out", "text": "hello"},
            {"kind": "log", "stream": "err", "text": "oops"},
        ])
        # A call that asks for no events gets the same result.
        self.assertEqual(self.run_op(h, "stream"), {"done": True})
        self.assertEqual(h.state, "ready")

    def test_progress_flood_is_limited_and_counted(self):
        h, _ = self.open()
        events = []
        out = self.run_op(h, "flood", {"count": 300}, events, events_per_second=5)
        delivered = sum(1 for e in events if e.get("text"))
        reported = sum(e.get("dropped", 0) for e in events)
        self.assertTrue(10 <= delivered <= 60, delivered)
        self.assertEqual(delivered + out["dropped"], 300)
        self.assertEqual(reported, out["dropped"])

    def test_progress_limits_reach_the_guest(self):
        h, _ = self.open()
        for rate, want in (
            ({}, {"declared": True, "events": 50, "bytes": 65536}),
            ({"events_per_second": 7, "bytes_per_second": 900}, {"declared": True, "events": 7, "bytes": 900}),
            ({"events_per_second": 7}, {"declared": True, "events": 7, "bytes": 65536}),
        ):
            self.assertEqual(self.run_op(h, "limits", events=[], **rate), want, rate)

    def test_progress_undeclared_operation(self):
        h, _ = self.open()
        events = []
        self.assertEqual(self.run_op(h, "plain", events=events), {"unsupported": True, "limits": False})
        self.assertEqual(events, [])

    def test_progress_text_is_split_on_characters(self):
        h, _ = self.open()
        long = "a" * 2047 + "\u20ac" + "b" * 10 + "\u00e9" * 2000
        events = []
        out = self.run_op(h, "split", {"text": long}, events)
        self.assertGreaterEqual(len(events), 3)
        self.assertEqual("".join(e["text"] for e in events), long)
        self.assertTrue(all(len(e["text"].encode("utf-8")) <= 2048 and e["stream"] == "out" for e in events))
        self.assertEqual(out["pieces"], len(events))

    def test_a_progress_callback_that_raises_is_raised_after_the_call(self):
        h, _ = self.open()

        def fail(event):
            raise ValueError("no thanks")

        with self.assertRaises(ValueError):
            h.call(CONTRACT, "stream", None, 5.0, progress=fail)
        self.assertEqual(h.state, "ready")
        self.assertEqual(self.run_op(h, "stream"), {"done": True})

    def test_reverse_answers(self):
        h, s = self.open()
        for op, payload, want in (
            ("sign", {"n": 1}, {"result": "signed"}),
            ("empty", None, {"result": None}),
            ("secret", None, {"error": {"code": "denied", "message": "reverse call refused"}}),
            ("fail", None, {"error": {"code": "operation_failed", "message": "host service failed"}}),
            ("errok", None, {"error": {"code": "policy", "message": "refused for you", "retry": 5}}),
            ("errretryok", None, {"error": {"code": "policy", "message": "x", "retry": 31536000000}}),
            ("big", None, {"error": {"code": "too_large", "message": "reverse call refused"}}),
        ):
            self.assertEqual(self.run_op(h, "call", {"op": op, "payload": payload}), want, op)
        self.assertEqual(h.state, "ready")

    def test_reverse_request_as_the_host_saw_it(self):
        h, s = self.open()
        self.run_op(h, "call", {"op": "sign", "payload": {"n": 1}})
        r = s.handled[-1]
        self.assertEqual((r["contract"], r["operation"], r["surface"], r["payload"]),
                         ({"name": "host.svc", "version": "v1"}, "sign", "signing", {"n": 1}))
        self.assertTrue(r.get("parent"))
        self.assertTrue(r.get("deadline"))

    def test_reverse_undeclared_is_refused_by_the_guest(self):
        h, s = self.open()
        out = self.run_op(h, "call", {"op": "nothere"})
        self.assertEqual(out["error"]["code"], "reverse_undeclared")
        self.assertEqual(s.authorized, [])

    def test_reverse_calls_in_sequence(self):
        h, _ = self.open()
        self.assertEqual(self.run_op(h, "twice"), {"first": "signed", "second": "signed"})

    def test_reverse_without_services_is_unavailable(self):
        h, _ = self.open(services=False)
        self.assertEqual(self.run_op(h, "call", {"op": "sign"})["error"]["code"], "reverse_unavailable")

    def test_progress_and_reverse_in_one_call(self):
        h, _ = self.open()
        events = []
        self.assertEqual(self.run_op(h, "stream", events=events), {"done": True})
        self.assertEqual(self.run_op(h, "call", {"op": "sign"}), {"result": "signed"})
        self.assertEqual(len(events), 3)


class ProcessFramesTest(FramesSuite, unittest.TestCase):
    """tests/frames_guest.py as a JSON-line process."""

    def make(self):
        return self.eng.process(self.descriptor, sys.executable, arguments=["-I", PROCESS])


class SourceFramesTest(FramesSuite, unittest.TestCase):
    """tests/testdata/frames_source_guest as a python-source guest."""

    def make(self):
        return self.eng.source(self.descriptor, TREE, self.eng.directory_digest(TREE))

    def test_hooks_run_on_the_calling_thread(self):
        h, s = self.open()
        self.run_op(h, "call", {"op": "sign"})
        self.assertEqual(s.threads, {threading.get_ident()})


if __name__ == "__main__":
    unittest.main()
