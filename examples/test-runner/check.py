"""Checks that the example works on this machine: python check.py"""
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import unittest

HOST = os.path.join(os.path.dirname(os.path.realpath(__file__)), "host.py")


class Check(unittest.TestCase):
    def setUp(self):
        self.dir = os.path.realpath(tempfile.mkdtemp(prefix="ext-test-runner-"))
        self.addCleanup(shutil.rmtree, self.dir)
        self.env = dict(os.environ, TEST_RUNNER_RUNS=os.path.join(self.dir, "runs"), SECRET="of the host")

    def project(self, name, **tests):
        for test, script in tests.items():
            path = os.path.join(self.dir, name, "tests", test)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="utf-8") as f:
                f.write("#!/bin/sh\n" + script)
            os.chmod(path, 0o755)
        return os.path.join(self.dir, name)

    def start(self, *projects):
        host = subprocess.Popen([sys.executable, HOST, "--json", *projects], env=self.env, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, universal_newlines=True)
        self.addCleanup(host.stderr.close)
        self.addCleanup(host.stdout.close)
        self.addCleanup(host.wait)
        self.addCleanup(host.kill)
        return host

    def items(self, text):
        return [json.loads(line) for line in text.splitlines() if line.startswith("{")]

    def finish(self, host, code):
        out, err = host.communicate(timeout=60)
        self.assertEqual(host.returncode, code, out[-2000:] + err)
        self.assertEqual(os.listdir(os.path.join(self.dir, "runs")), ["addon"], "a finished run leaves nothing")
        self.assertEqual(os.listdir(os.path.join(self.dir, "runs", "addon")), [])
        return out

    def until(self, host, line):
        seen = []
        for text in host.stdout:
            seen += self.items(text)
            if seen and seen[-1].get("line") == line:
                return seen
        self.fail("the host ended: " + host.stderr.read())

    def test_what_the_grant_leaves_out(self):
        outside = os.path.join(self.dir, "outside")
        with open(outside, "w", encoding="utf-8") as f:
            f.write("top secret")
        project = self.project("project", reads="cat '%s'" % outside, writes="echo changed > '%s'" % outside,
                               writes_the_project="echo changed > tests/reads",
                               sees_no_environment='echo "${SECRET-nothing}"', reads_its_own="cat tests/reads")
        out = self.finish(self.start(project), 1)
        ended = {i["test"]: i["exit"] == 0 for i in self.items(out) if "exit" in i}
        self.assertEqual(ended, {"reads": False, "writes": False, "writes_the_project": False,
                                 "sees_no_environment": True, "reads_its_own": True}, out)
        self.assertNotIn("top secret", out)
        self.assertIn('"nothing"', out)
        with open(outside, encoding="utf-8") as f:
            self.assertEqual(f.read(), "top secret")

    def test_all_of_the_output_in_order(self):
        project = self.project("project", counts="i=0; while [ $i -lt 20000 ]; do i=$((i + 1)); echo $i; done")
        items = self.items(self.finish(self.start(project), 0))
        self.assertEqual([i["seq"] for i in items], list(range(1, 20003)))
        self.assertEqual([i["line"] for i in items if "line" in i], [str(i) for i in range(1, 20001)])

    def test_one_run_is_stopped_and_the_session_goes_on(self):
        first = self.project("first", a="echo $PPID; echo up; while :; do sleep 1; done", b="echo never")
        second = self.project("second", a="echo $PPID")
        host = self.start(first, second)
        addon = self.until(host, "up")[1]["line"]  # the test's parent is the addon
        host.send_signal(signal.SIGINT)
        out = self.finish(host, 1)
        self.assertIn("  stopped\n", out)
        self.assertNotIn("never", out)
        self.assertEqual([i for i in self.items(out) if i.get("test") == "a"][-3:],
                         [{"seq": 1, "test": "a", "begins": True}, {"seq": 2, "test": "a", "line": addon},
                          {"seq": 3, "test": "a", "exit": 0}])

    def test_a_host_that_was_killed_goes_on_where_it_was(self):
        project = self.project("project", a="echo once", b="echo up; i=0; while [ $i -lt 30 ]; do i=$((i + 1)); echo $i; sleep 0.1; done",
                               c="echo last")
        host = self.start(project)
        seen = self.until(host, "5")
        host.kill()
        seen += self.items(host.stdout.read())
        out = self.finish(self.start(project), 0)
        self.assertIn(", from item ", out)
        rest = self.items(out)
        if rest[0]["seq"] == seen[-1]["seq"]:  # killed after it showed the item and before it saved that
            self.assertEqual(rest.pop(0), seen[-1])
        every = seen + rest
        self.assertEqual([i["seq"] for i in every], list(range(1, len(every) + 1)))
        begun = [i["test"] for i in every if "begins" in i]
        self.assertEqual(begun, ["a", "b", "b", "c"], "only the test that was cut off runs again")
        again = [i["line"] for i in every if i["test"] == "b" and "line" in i]
        self.assertEqual(again[-31:], ["up"] + [str(i) for i in range(1, 31)])


if __name__ == "__main__":
    unittest.main()
