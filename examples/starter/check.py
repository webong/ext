"""Checks that the example works on this machine: .ext/venv/bin/python check.py"""
import os
import signal
import subprocess
import sys
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
HOST = [sys.executable, os.path.join(HERE, "host.py")]


def run(*command, text=""):
    return subprocess.run(HOST + list(command), input=text, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          universal_newlines=True, timeout=60)


def started(script):
    host = subprocess.Popen(HOST + ["sh", "-c", script], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, universal_newlines=True)
    return host, host.stdout.readline().strip()


class Check(unittest.TestCase):
    def test_output_and_exit_status(self):
        done = run("sh", "-c", "echo out; echo err >&2; exit 3")
        self.assertEqual((done.stdout, done.stderr, done.returncode), ("out\n", "err\n", 3))

    def test_input(self):
        done = run("sort", text="b\nc\na\n")
        self.assertEqual((done.stdout, done.stderr, done.returncode), ("a\nb\nc\n", "", 0))

    def test_nothing_is_lost(self):
        done = run("sh", "-c", "i=0; while [ $i -lt 200000 ]; do i=$((i + 1)); echo $i; done")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(done.stdout.split(), [str(i) for i in range(1, 200001)])

    def test_a_command_that_does_not_exist(self):
        done = run("no-such-command")
        self.assertEqual(done.returncode, 1)
        self.assertIn("not_started: cannot run no-such-command", done.stderr)

    def test_stop(self):
        host, first = started("trap 'echo bye; exit 5' TERM; echo up; while :; do sleep 1; done")
        self.assertEqual(first, "up")
        host.send_signal(signal.SIGINT)
        rest, errors = host.communicate(timeout=30)
        self.assertEqual((rest, host.returncode), ("bye\n", 5), errors)

    def test_a_command_ends_with_its_host(self):
        host, pid = started("echo $$; while :; do sleep 1; done")
        host.kill()
        host.communicate(timeout=30)
        until = time.monotonic() + 15
        while time.monotonic() < until:
            try:
                os.kill(int(pid), 0)
            except ProcessLookupError:
                return
            time.sleep(0.1)
        os.kill(int(pid), signal.SIGKILL)
        self.fail("the command outlived its host")


if __name__ == "__main__":
    unittest.main()
