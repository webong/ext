#!/usr/bin/env python3
"""Run the mobile peer transports between every ordered pair of JSON-line drivers.

Each driver (a Swift or Java MobilePeerDriver, or any other that speaks the same lines) holds one
identity key and serves example.echo/v1. For each ordered pair (caller, provider), including a
driver with itself, the runner checks:

  handoff   the caller seals a request URL to the provider's key, the provider answers it, and the
            caller opens the callback; the provider then refuses the same URL again (replay).
  session   the provider serves a paired session for the caller's key, and the caller connects,
            reads the descriptor and echoes a payload; a client pinning the wrong server key is
            refused.

Usage: check-mobile-peer-interop.py --driver NAME COMMAND [--driver NAME COMMAND ...]
"""

import argparse
from itertools import product
import json
import subprocess
import sys

RESPONSE_SECONDS = 20


class CheckError(Exception):
    pass


class Driver:
    def __init__(self, name, command):
        self.name = name
        self.process = subprocess.Popen(
            command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1
        )

    def call(self, method, payload=None):
        self.process.stdin.write(json.dumps({"method": method, "input": payload or {}}) + "\n")
        self.process.stdin.flush()
        line = self.process.stdout.readline()
        if not line:
            raise CheckError(f"{self.name}: driver exited during {method}")
        return json.loads(line)

    def ok(self, method, payload=None):
        answer = self.call(method, payload)
        if answer.get("status") != "ok":
            raise CheckError(f"{self.name} {method}: {answer.get('status')}: {answer.get('error')}")
        return answer["result"]

    def refused(self, method, payload=None):
        answer = self.call(method, payload)
        if answer.get("status") == "ok":
            raise CheckError(f"{self.name} {method}: accepted, want a refusal")
        return answer["status"]

    def close(self):
        self.process.stdin.close()
        try:
            self.process.wait(timeout=RESPONSE_SECONDS)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()


def handoff(caller, provider, keys):
    payload = {"hello": f"{caller.name}->{provider.name}", "n": 7}
    request = caller.ok("handoff.request", {"providerPublicKey": keys[provider.name], "payload": payload})
    url = request["url"]
    if "#ext=" not in url or not url.startswith("https://"):
        raise CheckError(f"handoff request URL is not an https #ext= link: {url[:64]}")
    reply = provider.ok("handoff.respond", {"url": url, "callerPublicKey": keys[caller.name]})
    got = caller.ok("handoff.receive", {"url": reply["url"]})["payload"]
    if got != payload:
        raise CheckError(f"handoff echoed {got!r}, want {payload!r}")
    status = provider.refused("handoff.respond", {"url": url, "callerPublicKey": keys[caller.name]})
    if status != "denied":
        raise CheckError(f"handoff replay refused with {status}, want denied")


def session(caller, provider, keys, wrong_key):
    payload = {"n": 42, "from": caller.name}
    endpoint = provider.ok("session.serve", {"clientPublicKey": keys[caller.name]})["endpoint"]
    try:
        got = caller.ok(
            "session.call",
            {"endpoint": endpoint, "serverPublicKey": keys[provider.name], "payload": payload},
        )
        if got["payload"] != payload:
            raise CheckError(f"session echoed {got['payload']!r}, want {payload!r}")
        identity = (got.get("descriptor") or {}).get("identity")
        if identity != {"id": "example.echo/svc", "revision": "1"}:
            raise CheckError(f"session descriptor identity {identity!r}")
        caller.refused(
            "session.call", {"endpoint": endpoint, "serverPublicKey": wrong_key, "payload": payload}
        )
    finally:
        provider.ok("session.stop")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--driver", nargs=2, action="append", metavar=("NAME", "COMMAND"), required=True)
    args = parser.parse_args()
    drivers = [Driver(name, [command]) for name, command in args.driver]
    failures = 0
    try:
        keys = {driver.name: driver.ok("key")["publicKey"] for driver in drivers}
        if len(set(keys.values())) != len(keys):
            raise CheckError("two drivers share an identity key")
        for caller, provider in product(drivers, drivers):
            others = [key for name, key in keys.items() if name not in (provider.name, caller.name)]
            wrong_key = others[0] if others else keys[caller.name]
            for check in ("handoff", "session"):
                label = f"{check} {caller.name} -> {provider.name}"
                try:
                    if check == "handoff":
                        handoff(caller, provider, keys)
                    else:
                        session(caller, provider, keys, wrong_key)
                    print(f"ok   {label}")
                except CheckError as error:
                    failures += 1
                    print(f"FAIL {label}: {error}")
    finally:
        for driver in drivers:
            driver.close()
    if failures:
        print(f"{failures} mobile peer interop checks failed")
        return 1
    print("all mobile peer interop checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
