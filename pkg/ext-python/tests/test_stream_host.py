"""Event streams through ext_io.host, from a Python guest as a process and as a source tree in
this process. The hosts offer no services: the engine takes the guest's signals itself, and the
poll is far longer than a test, so a read that waited for it would fail. It needs the engine's
shared library (EXT_HOST_LIBRARY); scripts/host-cases.sh runs it."""
import importlib.util
import os
import sys
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))

from ext_io import guest  # noqa: E402
from test_host import engine  # noqa: E402

TREE = os.path.join(HERE, "testdata", "stream_source_guest")


def descriptor():
    spec = importlib.util.spec_from_file_location("stream_descriptor", os.path.join(TREE, "__init__.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.DESCRIPTOR


class StreamSuite:
    def setUp(self):
        self.mod, self.eng = engine()
        self.h = self.make()
        self.addCleanup(self.h.destroy)
        self.h.start(10.0)

    def open(self, count):
        return self.h.open_stream({"count": count}, poll=3600)

    def failed(self, status, function, *args):
        with self.assertRaises(self.mod.HostError) as caught:
            function(*args)
        self.assertEqual(caught.exception.status, status)

    def test_a_stream(self):
        stream = self.open(500)
        seen = []
        while len(seen) < 500:
            batch = stream.read(10)
            self.assertTrue(batch.items)
            seen += batch.items
            stream.ack(batch.items[-1].seq)
        self.assertEqual(seen, [(i, i) for i in range(1, 501)])
        self.assertEqual(stream.read(0.05), ([], "running", None))
        # Input goes through while a read waits, and its echo ends that read.
        timer = threading.Timer(0.1, stream.send, ("hello",))
        began = time.monotonic()
        timer.start()
        self.assertEqual(stream.read(10).items, [(501, "hello")])
        self.assertLess(time.monotonic() - began, 5)
        timer.join()
        # Leave it, and read on from the item before.
        at = stream.position
        self.assertEqual((at.lifetime, at.after, at.input), ("process", 501, 1))
        stream.detach()
        self.failed("closed", stream.read)
        with self.h.resume_stream(at.id, 500, at.input, poll=3600) as again:
            self.assertEqual(again.read(10).items, [(501, "hello")])
            again.send("more")
            self.assertEqual(again.read(10).items, [(502, "more")])
            again.stop()
            self.assertEqual([i.value for i in again], ["bye"])
            self.assertEqual(again.read(10).state, "stopped")
            self.failed("sequence", again.send, "late")
            again.close()
        with self.h.resume_stream(at.id, 500, at.input) as gone:
            self.failed("not_found", gone.read, 10)
        self.assertEqual(self.h.state, "ready")

    def test_refusals(self):
        with self.assertRaises(guest.RemoteError) as caught:
            self.h.open_stream({"count": "many"})
        self.assertEqual((caught.exception.code, str(caught.exception)), ("invalid", "count is a number"))
        # A tree is imported once per process, so a stream another test left may still count.
        streams = []
        with self.assertRaises(guest.RemoteError) as caught:
            while len(streams) < 5:
                streams.append(self.open(0))
        self.assertEqual(caught.exception.code, "busy")
        self.assertGreater(len(streams), 0)
        for stream in streams:
            stream.close()
        self.open(0).close()

    def test_a_read_ends_with_the_host(self):
        stream = self.open(0)
        got = []

        def read():
            try:
                stream.read()
            except self.mod.HostError as e:
                got.append(e.status)

        reader = threading.Thread(target=read)
        reader.start()
        time.sleep(0.1)
        try:
            self.h.destroy()
        finally:
            reader.join(10)
        self.assertEqual(got, ["closed"])


class ProcessTest(StreamSuite, unittest.TestCase):
    def make(self):
        return self.eng.process(descriptor(), sys.executable, ["-I", os.path.join(HERE, "stream_guest.py")],
                                verify=lambda d: True, authorize=lambda r: True)


class SourceTest(StreamSuite, unittest.TestCase):
    def make(self):
        return self.eng.source(descriptor(), TREE, self.eng.directory_digest(TREE), verify=lambda d: True,
                               authorize=lambda r: True)


del StreamSuite

if __name__ == "__main__":
    unittest.main()
