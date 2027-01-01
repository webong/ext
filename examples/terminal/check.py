"""Checks that the example works on this machine, from a terminal this opens: python check.py PACKAGE"""
import fcntl
import os
import pty
import select
import shutil
import signal
import struct
import sys
import tempfile
import termios
import time
import unittest

HOST = os.path.join(os.path.dirname(os.path.realpath(__file__)), "host.py")
PACKAGE = os.path.realpath(sys.argv.pop(1)) if len(sys.argv) > 1 else sys.exit(__doc__)


class Terminal:
    """The user's side: a terminal with the host in it."""

    def __init__(self, *arguments):
        self.pid, self.fd = pty.fork()
        if not self.pid:
            os.environ["PS1"] = "$ "
            os.execv(sys.executable, [sys.executable, HOST, *arguments])
        self.seen = self.all = ""

    def resize(self, columns, rows):
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))

    def type(self, text):
        os.write(self.fd, text.encode())

    def more(self, until):
        if not select.select([self.fd], [], [], max(0, until - time.monotonic()))[0]:
            return False
        try:
            data = os.read(self.fd, 65536)
        except OSError:  # Linux: nobody has the other side any more
            data = b""
        self.seen += data.decode("utf-8", "replace")
        self.all += data.decode("utf-8", "replace")
        return bool(data)

    def expect(self, text):
        until = time.monotonic() + 20
        while text not in self.seen:
            if not self.more(until):
                raise AssertionError("waits for %r, has %r" % (text, self.seen))
        self.seen = self.seen.split(text, 1)[1]

    def ended(self):
        until = time.monotonic() + 20
        while self.more(until):
            pass
        while time.monotonic() < until:
            pid, status = os.waitpid(self.pid, os.WNOHANG)
            if pid:
                self.pid = None
                return os.WEXITSTATUS(status) if os.WIFEXITED(status) else -os.WTERMSIG(status)
            time.sleep(0.02)
        raise AssertionError("the host does not end: %r" % self.seen)

    def close(self):
        if self.pid:
            os.kill(self.pid, signal.SIGKILL)
            os.waitpid(self.pid, 0)
        os.close(self.fd)


class Check(unittest.TestCase):
    def open(self, *arguments):
        terminal = Terminal(*arguments)
        self.addCleanup(terminal.close)
        return terminal

    # What is typed is echoed, so each answer is one the command line does not hold.

    def test_a_shell(self):
        t = self.open(PACKAGE, "/bin/sh")
        t.expect("$ ")
        t.type("echo $((40 + 2))-\r")
        t.expect("42-")
        t.type("exit 7\r")
        self.assertEqual(t.ended(), 7)

    def test_the_window_changes(self):
        t = self.open(PACKAGE, "/bin/sh")
        t.expect("$ ")
        t.type("echo $((1 + 1))-\r")
        t.expect("2-")
        t.resize(101, 33)
        for _ in range(50):  # the host is told, and then tells the program
            t.type("stty size\r")
            time.sleep(0.1)
            t.more(time.monotonic() + 1)
            if "33 101" in t.seen:
                break
        t.expect("33 101")

    def test_an_interrupt_is_the_programs(self):
        t = self.open(PACKAGE, "/bin/sh", "-c", "trap 'echo caught; exit 3' INT; echo up; while :; do sleep 0.1; done")
        t.expect("up")
        t.type("\x03")
        t.expect("caught")
        self.assertEqual(t.ended(), 3)

    def test_hanging_up(self):
        t = self.open(PACKAGE, "/bin/sh", "-c", "trap 'echo bye; exit 4' HUP; echo up; while :; do sleep 0.1; done")
        t.expect("up")
        t.type("\x1d")
        t.expect("bye")
        t.ended()

    def test_only_one_directory(self):
        outside, inside = (os.path.realpath(tempfile.mkdtemp(prefix="ext-terminal-")) for _ in range(2))
        for directory in (outside, inside):
            self.addCleanup(shutil.rmtree, directory)
        with open(os.path.join(outside, "secret"), "w", encoding="utf-8") as f:
            f.write("keep" + "out")
        t = self.open("--only", inside, PACKAGE)
        t.expect("confined by")
        t.expect("$ ")
        t.type("cat '%s/secret' || echo re''fused\r" % outside)
        t.expect("refused")
        t.type("echo mi''ne > file; cat file\r")
        t.expect("mine")
        t.type("exit\r")
        self.assertEqual(t.ended(), 0)
        self.assertNotIn("keepout", t.all)


if __name__ == "__main__":
    unittest.main()
