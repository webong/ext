"""python-source guests (docs/adr-source-guests.md): Engine.source imports a tree of Python
source in this process, held to the tree's digest.

It needs the engine's shared library (EXT_HOST_LIBRARY). It runs every case of
lib/pledge/testdata/v1/host-cases.json on tests/testdata/source_guest, then what a source guest adds:
the digest, the tree's bounds and links, the package the tree is imported as, and one import
per tree. Without the library these tests are skipped, or fail when EXT_HOST_REQUIRED=1.
scripts/host-cases.sh runs them."""
import json
import os
import shutil
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
from ext_io import guest  # noqa: E402

import test_host  # noqa: E402
from test_host import engine, fixture  # noqa: E402

TREE = os.path.join(HERE, "testdata", "source_guest")

PROBE = '''
from ext_io import guest
DESCRIPTOR = {
    "apiVersion": "ext.io.pc/v1",
    "identity": {"id": "ext/conformance", "revision": "fixture-1"},
    "contracts": [{"name": "ext.conformance", "version": "v1", "operations": [
        {"name": "echo"}, {"name": "wait"}, {"name": "private-error"}, {"name": "public-error"}]}],
}
%s
GUEST = guest.Guest(DESCRIPTOR, lambda contract, operation, payload: probe(payload))
'''


def tree(files):
    root = tempfile.mkdtemp()
    for path, text in files.items():
        full = os.path.join(root, *path.split("/"))
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "wb") as f:
            f.write(text.encode("utf-8") if isinstance(text, str) else text)
    return root


class SourceCasesTest(unittest.TestCase):
    """Every case of host-cases.json, on the conformance guest as a source tree."""

    def test_host_cases(self):
        host, eng = engine()
        cases = fixture("host-cases.json")
        descriptor = fixture(cases["descriptor"])
        digest = eng.directory_digest(TREE)
        runner = test_host.HostCasesTest()
        for case in cases["cases"]:
            with self.subTest(case=case["name"]):
                d = json.loads(json.dumps(descriptor))
                if case.get("revision"):
                    d["identity"]["revision"] = case["revision"]
                verify = (lambda _: False) if case.get("verify") == "deny" else None
                authorize = (lambda _: False) if case.get("authorize") == "deny" else None
                with eng.source(d, TREE, digest, verify=verify, authorize=authorize) as h:
                    want = case.get("start", "ok")
                    try:
                        h.start(5.0)
                        got = "ok"
                    except host.HostError as e:
                        got = e.status
                    self.assertEqual(got, want, "start")
                    if got != "ok":
                        continue
                    for i, step in enumerate(case.get("steps", [])):
                        if step.get("close"):
                            h.close()
                        elif "state" in step:
                            self.assertEqual(h.state, step["state"], "step %d" % i)
                        else:
                            runner.run_call(host, h, cases["contract"], i, step)


class SourceTest(unittest.TestCase):
    def setUp(self):
        self.host, self.eng = engine()
        self.descriptor = fixture("descriptor.json")
        self.contract = self.descriptor["contracts"][0]
        self.roots = []

    def tearDown(self):
        for root in self.roots:
            shutil.rmtree(root, ignore_errors=True)

    def tree(self, files):
        root = tree(files)
        self.roots.append(root)
        return root

    def probe(self, body, **extra):
        files = {"__init__.py": PROBE % body}
        files.update(extra)
        return self.tree(files)

    def start(self, root, digest=None, **options):
        h = self.eng.source(self.descriptor, root, digest or self.eng.directory_digest(root), **options)
        try:
            h.start(5.0)
            return h, "ok"
        except self.host.HostError as e:
            h.destroy()
            return None, e.status

    def echo(self, h, payload=None):
        return h.call(self.contract, "echo", payload or {})

    def test_the_digest_is_the_engines(self):
        from ext_io.host import _source

        digest = self.eng.directory_digest(TREE)
        self.assertRegex(digest, "^[0-9a-f]{64}$")
        self.assertEqual(_source.directory_digest(_source.read_tree(TREE)), digest)

    def test_a_tree_that_is_not_its_digest_does_not_start(self):
        digest = self.eng.directory_digest(TREE)
        other = ("1" if digest[0] == "0" else "0") + digest[1:]
        self.assertEqual(self.start(TREE, other)[1], "mismatch")

    def test_the_tree_is_read_when_the_host_starts(self):
        root = self.probe("def probe(payload):\n    return 1\n")
        h = self.eng.source(self.descriptor, root, self.eng.directory_digest(root))
        with open(os.path.join(root, "__init__.py"), "a") as f:
            f.write("\n# changed\n")
        with h:
            with self.assertRaises(self.host.HostError) as e:
                h.start(5.0)
            self.assertEqual(e.exception.status, "mismatch")

    def test_the_arguments_are_checked(self):
        digest = self.eng.directory_digest(TREE)
        with self.assertRaises(ValueError):
            self.eng.source(self.descriptor, "relative/tree", digest)
        with self.assertRaises(ValueError):
            self.eng.source(self.descriptor, TREE, "abc")
        with self.assertRaises(ValueError):
            self.eng.source(self.descriptor, TREE, digest.upper())

    def test_a_tree_without_a_guest_does_not_start(self):
        self.assertEqual(self.start(self.tree({"main.py": "x = 1\n"}))[1], "invalid")
        self.assertEqual(self.start(self.tree({"__init__.py": "GUEST = 1\n"}))[1], "invalid")
        self.assertEqual(self.start(self.tree({"__init__.py": "raise RuntimeError('broken')\n"}))[1], "invalid")
        self.assertEqual(self.start(self.tree({"__init__.py": "this is not Python\n"}))[1], "invalid")
        self.assertEqual(self.start(self.tree({"__init__.py": b"\xff\xfe\n"}))[1], "invalid")

    def test_the_tree_is_bounded(self):
        root = self.probe("def probe(payload):\n    return 1\n", **{"data.txt": "-" * 4096})
        self.assertEqual(self.start(root, max_source_bytes=4096)[1], "invalid")
        self.assertEqual(self.start(root, max_source_files=1)[1], "invalid")
        h, status = self.start(root)
        self.assertEqual(status, "ok")
        h.destroy()

    @unittest.skipIf(os.name == "nt", "symbolic links need privileges on Windows")
    def test_links_in_the_tree_are_refused(self):
        root = self.probe("def probe(payload):\n    return 1\n")
        digest = self.eng.directory_digest(root)
        os.symlink("__init__.py", os.path.join(root, "link.py"))
        self.assertEqual(self.start(root, digest)[1], "invalid")

    def test_modules_come_from_the_tree_as_a_package_of_its_own(self):
        root = self.probe(
            "from .lib import counter\nfrom . import lib\n"
            "def probe(payload):\n"
            "    counter.n += 1\n"
            "    return {'n': counter.n, 'name': lib.NAME, 'package': __name__.startswith('_ext_source_'),\n"
            "            'file': __spec__.origin.startswith('ext-source://')}\n",
            **{"lib/__init__.py": "NAME = 'lib'\n", "lib/counter.py": "n = 0\n"})
        h, status = self.start(root)
        self.assertEqual(status, "ok")
        with h:
            self.assertEqual(self.echo(h), {"n": 1, "name": "lib", "package": True, "file": True})
            self.assertEqual(self.echo(h), {"n": 2, "name": "lib", "package": True, "file": True})
        self.assertNotIn("lib", sys.modules)

    def test_a_tree_is_imported_once_per_process(self):
        root = self.probe("COUNT = [0]\ndef probe(payload):\n    COUNT[0] += 1\n    return COUNT[0]\n")
        a, _ = self.start(root)
        b, _ = self.start(root)
        with a, b:
            self.assertEqual(self.echo(a), 1)
            self.assertEqual(self.echo(b), 2)

    def test_two_trees_with_the_same_modules_do_not_collide(self):
        body = "from .handler import value\ndef probe(payload):\n    return value\n"
        a, _ = self.start(self.probe(body, **{"handler.py": "value = 'a'\n"}))
        b, _ = self.start(self.probe(body, **{"handler.py": "value = 'b'\n"}))
        with a, b:
            self.assertEqual(self.echo(a), "a")
            self.assertEqual(self.echo(b), "b")

    def test_a_guest_watches_its_own_deadline(self):
        h, _ = self.start(TREE)
        with h:
            with self.assertRaises((self.host.HostError, guest.RemoteError)):
                h.call(self.contract, "wait", None, 0.1)


if __name__ == "__main__":
    unittest.main()
