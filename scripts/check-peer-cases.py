#!/usr/bin/env python3
"""Run shared peer cases with every ordered pair of JSON-line drivers."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from itertools import product
import json
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import tempfile
import time


ACTORS = ("owner", "consumer")
RESPONSE_SECONDS = 10
MAX_WAIT_MS = 10_000
MAX_RESPONSE_BYTES = 32 * 1024 * 1024


class CaseError(Exception):
    pass


class Driver:
    def __init__(self, command, ledger, env, stderr):
        self.stderr = stderr
        self.process = subprocess.Popen(
            [*command, ledger],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=stderr,
            env=env,
            bufsize=0,
            start_new_session=True,
        )
        os.set_blocking(self.process.stdin.fileno(), False)
        os.set_blocking(self.process.stdout.fileno(), False)

    def exchange(self, request):
        deadline = time.monotonic() + RESPONSE_SECONDS
        line = json.dumps(request, separators=(",", ":"), allow_nan=False).encode() + b"\n"
        view = memoryview(line)
        while view:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise CaseError("timed out sending request")
            _, writable, _ = select.select([], [self.process.stdin], [], remaining)
            if not writable:
                raise CaseError("timed out sending request")
            view = view[os.write(self.process.stdin.fileno(), view):]

        data = bytearray()
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise CaseError("timed out waiting for response")
            readable, _, _ = select.select([self.process.stdout], [], [], remaining)
            if not readable:
                raise CaseError("timed out waiting for response")
            chunk = os.read(self.process.stdout.fileno(), 64 * 1024)
            if not chunk:
                raise CaseError("driver closed stdout before replying")
            line, end, extra = chunk.partition(b"\n")
            data.extend(line)
            if len(data) > MAX_RESPONSE_BYTES:
                raise CaseError("driver response exceeds the frame limit")
            if end:
                if extra:
                    raise CaseError("driver sent more than one response")
                break

        reply = json.loads(data)
        if not isinstance(reply, dict) or not isinstance(reply.get("status"), str):
            raise CaseError("driver must reply with a JSON object containing a string status")
        return reply

    def crash(self):
        if self.process.poll() is not None:
            raise CaseError("driver exited before the requested crash")
        self.kill()

    def kill(self):
        try:
            os.killpg(self.process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        self.process.wait(timeout=RESPONSE_SECONDS)

    def close(self):
        self.process.stdin.close()
        try:
            self.process.wait(timeout=0.25)
        except subprocess.TimeoutExpired:
            self.kill()
        finally:
            self.process.stdout.close()

    def diagnostics(self):
        fd = self.stderr.fileno()
        start = max(0, os.fstat(fd).st_size - 4096)
        return os.pread(fd, 4096, start).decode(errors="replace").strip()


def check_reply(reply, expect):
    for key, value in expect.items():
        actual = reply.get(key)
        if key == "status" and isinstance(value, list):
            match = actual in value
        else:
            # Preserve JSON types as well as values, including false versus zero.
            match = key in reply and json.dumps(actual, sort_keys=True) == json.dumps(
                value, sort_keys=True
            )
        if not match:
            raise CaseError(f"expected {json.dumps(expect)}, got {json.dumps(reply)}")


def run_case(case, executables, env):
    # Short paths fit Darwin's sockaddr_un; the case owns crash leftovers.
    with tempfile.TemporaryDirectory(prefix="ext-peer-", dir="/tmp") as root, ExitStack() as stack:
        ledger = str(Path(root, "ledger").resolve())
        drivers = {}
        for actor, command in zip(ACTORS, executables):
            stderr = stack.enter_context(tempfile.TemporaryFile())
            driver = Driver(command, ledger, dict(env, TMPDIR=root), stderr)
            stack.callback(driver.close)
            drivers[actor] = driver

        publications = {}
        for index, step in enumerate(case["steps"], 1):
            actor = step["actor"]
            driver = drivers[actor]
            request = step["request"]
            action = request["action"]
            try:
                if action == "crash":
                    driver.crash()
                    reply = {"status": "ok"}
                elif action == "wait":
                    milliseconds = request.get("milliseconds")
                    if type(milliseconds) is not int or not 0 <= milliseconds <= MAX_WAIT_MS:
                        raise CaseError(f"wait requires integer milliseconds in 0..{MAX_WAIT_MS}")
                    time.sleep(milliseconds / 1000)
                    reply = {"status": "ok"}
                else:
                    if "sessionFrom" in request:
                        request = request.copy()
                        reference = request.pop("sessionFrom")
                        if action != "connect" or "session" in request or not isinstance(reference, str):
                            raise CaseError("sessionFrom requires a connect request without a session")
                        if reference not in publications:
                            raise CaseError(f"unknown prior publication {reference!r}")
                        request["session"] = publications[reference]
                    reply = driver.exchange(request)
                    if action == "publish" and reply["status"] == "ok":
                        result = reply.get("result")
                        session = result.get("session") if isinstance(result, dict) else None
                        if not isinstance(session, dict) or not all(
                            isinstance(session.get(key), str) and session[key] for key in ("namespace", "id")
                        ):
                            raise CaseError("successful publication must return a session reference")
                        publications[f"{actor}.{request['name']}"] = session
                check_reply(reply, step["expect"])
            except (CaseError, OSError, ValueError, subprocess.TimeoutExpired) as error:
                diagnostics = driver.diagnostics()
                detail = f"\n  driver stderr: {diagnostics}" if diagnostics else ""
                raise CaseError(f"step {index} {actor}.{action}: {error}{detail}") from error


def load_cases(path):
    with path.open(encoding="utf-8") as source:
        fixture = json.load(source)
    if not isinstance(fixture, dict) or not isinstance(fixture.get("descriptor"), dict):
        raise CaseError("fixtures require a descriptor object")
    cases = fixture.get("cases")
    if not isinstance(cases, list) or not cases:
        raise CaseError("fixtures require at least one case")
    names = set()
    for case in cases:
        if not isinstance(case, dict) or not isinstance(case.get("name"), str) or not case["name"]:
            raise CaseError("case must have a nonempty name")
        name = case["name"]
        if name in names:
            raise CaseError(f"duplicate case {name!r}")
        names.add(name)
        if not isinstance(case.get("steps"), list) or not case["steps"]:
            raise CaseError(f"{name}: case requires at least one step")
        for index, step in enumerate(case["steps"], 1):
            if not isinstance(step, dict) or step.get("actor") not in ACTORS:
                raise CaseError(f"{name}: step {index} requires an owner or consumer")
            request, expect = step.get("request"), step.get("expect")
            if not isinstance(request, dict) or not isinstance(request.get("action"), str):
                raise CaseError(f"{name}: step {index} requires a request with an action")
            if request["action"] == "publish" and not isinstance(request.get("name"), str):
                raise CaseError(f"{name}: step {index} publication requires a name")
            if not isinstance(expect, dict) or expect.keys() - {"status", "result"}:
                raise CaseError(f"{name}: step {index} requires an expected response")
            statuses = expect.get("status")
            if isinstance(statuses, str):
                statuses = [statuses]
            if not isinstance(statuses, list) or not statuses or not all(
                isinstance(status, str) and status for status in statuses
            ):
                raise CaseError(f"{name}: step {index} requires a status or list of statuses")
    return fixture["descriptor"], cases


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cases", type=Path, required=True)
    parser.add_argument("--driver", action="append", nargs=2, metavar=("NAME", "EXECUTABLE"), default=[])
    parser.add_argument("--sdk", action="append", nargs=2, metavar=("NAME", "BRIDGE"),
                        help="run the shared driver through a binding's JSON-line bridge", default=[])
    parser.add_argument("--reference", help="run self-pairings and both directions with this driver")
    parser.add_argument("--jobs", type=int, default=1, help="number of independent cases to run at once")
    args = parser.parse_args()
    if os.name != "posix":
        parser.error("the local peer conformance runner requires POSIX")

    if not args.driver and not args.sdk:
        parser.error("supply at least one --driver or --sdk")
    if not 1 <= args.jobs <= 16:
        parser.error("--jobs must be between 1 and 16")
    drivers = {}
    driver_script = Path(__file__).resolve().parents[1] / "tests/crosslang/testdata/peer-sdk/driver.py"
    for entries, prefix in ((args.driver, []), (args.sdk, [sys.executable, driver_script, "--bridge"])):
        for name, executable in entries:
            if name in drivers:
                parser.error(f"duplicate driver name {name!r}")
            path = Path(executable).resolve()
            if not path.is_file() or not os.access(path, os.X_OK):
                parser.error(f"{name}: executable required at {path}")
            drivers[name] = [*prefix, path]
    if args.reference and args.reference not in drivers:
        parser.error("--reference must name a supplied driver")
    try:
        descriptor, cases = load_cases(args.cases)
        env = dict(os.environ, EXT_PEER_CASE_DESCRIPTOR=json.dumps(descriptor, separators=(",", ":"), allow_nan=False))
    except (CaseError, OSError, ValueError) as error:
        parser.error(str(error))

    pairings = [(owner, consumer) for owner, consumer in product(drivers, repeat=2)
                if not args.reference or owner == consumer or args.reference in (owner, consumer)]

    def check(item):
        owner, consumer, case = item
        label = f"owner={owner} consumer={consumer} {case['name']}"
        try:
            run_case(case, (drivers[owner], drivers[consumer]), env)
            return label, None
        except (CaseError, OSError, subprocess.TimeoutExpired) as error:
            return label, error

    failures = 0
    with ThreadPoolExecutor(max_workers=args.jobs) as workers:
        for label, error in workers.map(check, ((owner, consumer, case) for owner, consumer in pairings
                                                for case in cases)):
            if error is None:
                print(f"PASS {label}", flush=True)
            else:
                failures += 1
                print(f"FAIL {label}: {error}", file=sys.stderr, flush=True)
    total = len(pairings) * len(cases)
    print(f"Peer cases: {total - failures}/{total} passed.")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
