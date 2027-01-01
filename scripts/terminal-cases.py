#!/usr/bin/env python3
"""Runs the cases of ext.system.terminal/v1 (tests/fixtures/system/terminal/v1) against a guest, through the
engine's host.

  terminal-cases.py GUEST [ARG...]     EXT_HOST_LIBRARY names the engine's shared library

Cases run several at a time. EXT_TERMINAL_CONFINE=require makes a machine that cannot confine a failure."""
import base64
import concurrent.futures
import json
import os
import pathlib
import re
import signal
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "pkg" / "ext-python"))
from ext_io.guest import RemoteError  # noqa: E402
from ext_io.host import Engine  # noqa: E402

WINDOWS = os.name == "nt"
SYSTEM = "windows" if WINDOWS else "posix"
WAIT = 30
# What draws: OSC strings, CSI sequences, two-character escapes, and the other controls but tab and newline.
DRAWING = re.compile(r"\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)|\x1b\[[0-?]*[ -/]*[@-~]|\x1b[()][A-Z0-9]|\x1b.|[\x00-\x08\x0b-\x1a\x1c-\x1f]")


def here(value):
    """A value that differs by system."""
    return value.get(SYSTEM) if isinstance(value, dict) and set(value) <= {"posix", "windows"} else value


def alive(pid):
    if WINDOWS:
        import ctypes
        kernel = ctypes.WinDLL("kernel32")
        kernel.OpenProcess.restype = ctypes.c_void_p
        handle = kernel.OpenProcess(0x00100000, False, pid)  # SYNCHRONIZE
        if not handle:
            return False
        waiting = kernel.WaitForSingleObject(ctypes.c_void_p(handle), 0) == 0x102
        kernel.CloseHandle(ctypes.c_void_p(handle))
        return waiting
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False


class Session:
    def __init__(self, host, parameters):
        self.stream, self.open = host.open_stream(parameters), True
        self.raw, self.started, self.exit, self.batch = b"", None, None, None

    @property
    def text(self):
        return DRAWING.sub("", self.raw.decode("utf-8", "replace"))

    def close(self):
        if self.open:
            self.open = False
            self.stream.close()

    def read(self, timeout):
        self.batch = self.stream.read(timeout=timeout)
        for item in self.batch.items:
            (kind, value), = item.value.items()
            assert self.exit is None, "an item after the exit"
            assert (self.started is None) == (kind == "started"), f"{kind} first, or started twice"
            if kind == "started":
                self.started = value
            elif kind == "output":
                data = base64.b64decode(value, validate=True)
                assert 0 < len(data) <= 65536, "an output of %d bytes" % len(data)
                self.raw += data
            else:
                assert kind == "exit", kind
                self.exit = value
        if self.batch.items:
            self.stream.ack(self.batch.items[-1].seq)
        return self.batch.state

    def until(self, done, what):
        end = time.monotonic() + WAIT
        while not done():
            over = self.batch is not None and self.batch.state != "running" and not self.batch.items
            assert not over and time.monotonic() < end, f"{what}; {self.batch and self.batch.state}, {self.text[-2000:]!r}"
            self.read(0.5)


def run(host, case, fill, confines):
    if here(case["program"]) is None or (isinstance(case["program"], dict) and SYSTEM not in case["program"]):
        return "another system's"
    if case.get("confined") and not confines:
        return "this machine cannot confine"
    environment = [] if WINDOWS else ["PATH=/usr/bin:/bin"]
    parameters = {"argv": here(case["program"]), "environment": environment + case.get("environment", []),
                  "size": case.get("size", {"columns": 80, "rows": 24})}
    if "directory" in case:
        parameters["directory"] = case["directory"]
    if "grant" in case:
        parameters["sandbox"] = {"grant": here(case["grant"]), "accept": ["lifecycle.fresh"]}
    session = Session(host, fill(parameters))
    child = None
    try:
        for step in case["steps"]:
            (kind, value), = step.items()
            value = here(value)
            if kind == "expect":
                session.until(lambda: value in session.text, f"waits for {value!r}")
            elif kind == "write":
                session.stream.send({"write": base64.b64encode(value.encode()).decode()})
            elif kind == "resize":
                session.stream.send({"resize": value})
            elif kind == "send":
                session.stream.send(value)
            elif kind == "stop":
                session.stream.stop()
            elif kind == "close":
                session.close()
            elif kind == "child":
                found = re.compile(re.escape(value) + r"(\d+)\.")
                session.until(lambda: found.search(session.text), "waits for a child")
                child = int(found.search(session.text).group(1))
                assert alive(child), f"child {child} does not run"
            elif kind == "ended":
                end = time.monotonic() + WAIT
                while alive(child):
                    assert time.monotonic() < end, f"child {child} outlives the terminal"
                    time.sleep(0.02)
            else:
                raise AssertionError(f"no step {kind}")
        if "state" not in case:
            return None
        session.until(lambda: session.batch and session.batch.state != "running", "waits for the end")
        state, error = session.batch.state, session.batch.error
        assert state == case["state"], f"{state} ({error}), want {case['state']}: {session.text[-2000:]!r}"
        assert error is None or error.code == case.get("code"), f"{error}"
        if state != "failed":
            assert session.exit is not None, "no exit"
            want = here(case.get("exit"))
            assert want is None or session.exit.get("code") == want, f"{session.exit}, want {want}: {session.text[-2000:]!r}"
        boundary = session.started["boundary"]["boundary"]
        assert boundary == case.get("boundary", "process"), boundary
        assert session.started["pid"] > 0
        assert "absent" not in case or case["absent"] not in session.text, "what must not be read was"
        return None
    finally:
        session.close()


def main():
    guest = [os.path.abspath(sys.argv[1]), *sys.argv[2:]]
    cases = json.loads((ROOT / "tests/fixtures/system/terminal/v1/cases.json").read_text("utf-8"))
    hello = {"apiVersion": "ext.io.pc/v1", "id": "hello", "operation": "session.hello",
             "deadline": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() + 60))}
    answer = subprocess.run(guest, input=json.dumps(hello) + "\n", stdout=subprocess.PIPE, text=True, timeout=60)
    descriptor = json.loads(answer.stdout.splitlines()[0])["payload"]
    offered = {(c["name"], c["version"]) for c in descriptor["contracts"]}
    assert offered == {("ext.system.terminal", "v1"), ("ext.stream", "v2")}, offered
    # A host starts the package by what ext.json says, and refuses a guest that then says anything else.
    package = {"linux": "ext-linux/act/terminal/guest", "darwin": "ext-darwin/act/terminal/Guest",
               "win32": "ext-windows/act/terminal/Guest"}[sys.platform]
    manifest = json.loads((ROOT / "pkg" / package / "ext.json").read_text("utf-8"))
    manifest["identity"]["revision"] = descriptor["identity"]["revision"]
    for field in ("identity", "contracts", "reverse"):
        assert descriptor[field] == manifest[field], f"{field}: the guest says {descriptor[field]}, ext.json {manifest[field]}"

    failures, skips, count = 0, 0, 0
    with tempfile.TemporaryDirectory() as made:
        directory = os.path.realpath(made)
        os.chmod(directory, 0o755)
        pathlib.Path(directory, "secret").write_text("keepout")
        system = os.path.join(os.environ.get("SystemRoot", ""), "System32").replace("\\", "/")
        names = {"${DIRECTORY}": directory.replace("\\", "/"), "${SYSTEM}": system,
                 "${PROGRAM}": system + "/cmd.exe" if WINDOWS else "/bin/sh"}

        def fill(value):
            if isinstance(value, str):
                # cmd's own commands take a slash for an option, so the path they are given has none.
                value = value.replace("${DIRECTORY}\\", directory + "\\")
                for name, real in names.items():
                    value = value.replace(name, real)
                return value
            if isinstance(value, list):
                return [fill(v) for v in value]
            return {k: fill(v) for k, v in value.items()} if isinstance(value, dict) else value

        library = os.environ.get("EXT_HOST_LIBRARY") or os.environ.get("EXT_PLEDGE_LIBRARY")
        environment = [f"{k}={v}" for k, v in os.environ.items() if k in ("SystemRoot", "LOCALAPPDATA", "TEMP", "TMP", "EXT_HOST_LIBRARY", "DOTNET_ROOT", "ASAN_OPTIONS")]
        with Engine(library).process(descriptor, guest[0], guest[1:], environment=environment, stderr_bytes=65536) as host:
            host.start(30)
            described = host.call({"name": "ext.system.terminal", "version": "v1"}, "describe", {})
            assert set(described) == {"driver", "confines"} and described["driver"] == ("conpty" if WINDOWS else "pty"), described
            confines = described["confines"]
            assert confines or os.environ.get("EXT_TERMINAL_CONFINE") != "require", "this machine cannot confine"

            for case in cases["open"]:
                count += 1
                if case.get("confined") and not confines:
                    skips += 1
                    print(f"skip open, {case['name']}: this machine cannot confine")
                    continue
                try:
                    host.open_stream(fill(case["parameters"])).close()
                    code = None
                except RemoteError as error:
                    code = error.code
                if code != case["code"]:
                    failures += 1
                    print(f"FAIL open, {case['name']}: {code}, want {case['code']}")
            with concurrent.futures.ThreadPoolExecutor(6) as pool:
                running = [(case, pool.submit(run, host, case, fill, confines)) for case in cases["session"]]
                for case, result in running:
                    count += 1
                    try:
                        skipped = result.result()
                        if skipped:
                            skips += 1
                            print(f"skip {case['name']}: {skipped}")
                    except Exception as error:  # noqa: BLE001
                        failures += 1
                        print(f"FAIL {case['name']}: {type(error).__name__} {error}")
            if failures:
                print(host.stderr)
    print(f"terminal: {count - failures - skips} of {count} cases passed, {skips} skipped")
    return failures != 0


if __name__ == "__main__":
    sys.exit(main())
