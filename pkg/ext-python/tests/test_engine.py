"""ext_io.engine on lib/ledger and lib/agenda: the cases every language's binding runs
(lib/<library>/testdata/binding/v1/cases.json). Needs EXT_LEDGER_LIBRARY and EXT_AGENDA_LIBRARY;
scripts/library-cases.sh builds both and runs it."""
import gc
import json
import os
import sys
import tempfile
import threading
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))

from ext_io import engine  # noqa: E402


def matches(want, got):
    if isinstance(want, dict):
        return isinstance(got, dict) and (bool(want) or not got) and all(
            name in got and matches(value, got[name]) for name, value in want.items())
    if isinstance(want, list):
        return isinstance(got, list) and len(want) == len(got) and all(map(matches, want, got))
    return isinstance(want, bool) == isinstance(got, bool) and want == got


def library(name):
    variable = name.upper() + "_LIBRARY"
    if not os.environ.get(variable):
        if os.environ.get("EXT_LIBRARY_REQUIRED"):
            raise AssertionError("%s is required" % variable)
        raise unittest.SkipTest("set %s, or run scripts/library-cases.sh" % variable)
    return engine.Library(name)


class CasesTest(unittest.TestCase):
    def run_step(self, lib, objects, directory, step):
        input = dict(step.get("input", {}))
        input.update((member, objects[name]) for member, name in step.get("objects", {}).items())
        input.update((member, os.path.join(directory, name)) for member, name in step.get("paths", {}).items())
        if "open" in step:
            objects[step["as"]] = lib.open(step["open"], **input)
            return None
        if "close" in step:
            return objects[step["close"]].close()
        return (objects[step["on"]] if "on" in step else lib).call(step["call"], **input)

    def run_cases(self, name):
        lib = library(name)
        with open(os.path.join(HERE, "../../../lib", name[4:], "testdata/binding/v1/cases.json"), encoding="utf-8") as f:
            cases = json.load(f)["cases"]
        for case in cases:
            with self.subTest(case["name"]), tempfile.TemporaryDirectory() as directory:
                objects = {}
                for step in case["steps"]:
                    if "code" in step:
                        with self.assertRaises(engine.EngineError, msg=step) as caught:
                            self.run_step(lib, objects, directory, step)
                        self.assertEqual(caught.exception.status, step["code"], step)
                        continue
                    got = self.run_step(lib, objects, directory, step)
                    if "expect" in step:
                        self.assertTrue(matches(step["expect"], got), "%s\ngot %r" % (step, got))

    def test_ledger(self):
        self.run_cases("ext_ledger")

    def test_agenda(self):
        self.run_cases("ext_agenda")


class LibraryTest(unittest.TestCase):
    def test_what_cannot_be_loaded(self):
        with self.assertRaises(OSError):
            engine.Library("ext_ledger", "/does/not/exist/libext_ledger.so")
        with self.assertRaises(ValueError):
            engine.Library("../ext_ledger")
        with self.assertRaises(OSError):
            engine.Library("ext_ledger", library("ext_agenda") and os.environ["EXT_AGENDA_LIBRARY"])

    def test_an_object_left_behind_is_closed_after_those_built_on_it(self):
        ledger = library("ext_ledger")
        store = ledger.open("store", backend="memory")
        handle = store._handle
        watch = ledger.open("watch", store=store, buffer=8)
        del store
        gc.collect()
        self.assertEqual(ledger._run(handle, "changes", {"limit": 1}), [])
        del watch
        gc.collect()
        with self.assertRaises(engine.EngineError) as caught:
            ledger._run(handle, "changes", {"limit": 1})
        self.assertEqual(caught.exception.status, "not_found")

    def test_a_call_that_waits_holds_up_no_other_thread(self):
        ledger = library("ext_ledger")
        with ledger.open("store", backend="memory") as store, ledger.open("watch", store=store, buffer=8) as watch:
            store.call("register", schema={"namespace": "test.threads", "version": "1"})
            timer = threading.Timer(0.1, lambda: store.call("apply", transaction={
                "namespace": "test.threads", "vertices": [{"id": "a", "kind": "test.threads/node"}]}))
            timer.start()
            self.assertEqual(watch.call("next", timeout_ms=10000)["cursor"], 1)
            timer.join()


if __name__ == "__main__":
    unittest.main()
