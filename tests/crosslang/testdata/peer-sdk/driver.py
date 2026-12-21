#!/usr/bin/env python3
"""Drive the shared peer cases through a described C peer binding.

The directory of live peers is the caller's: this driver answers each peer_directory event
from a file store of lib/ledger, which it opens itself. The two libraries never meet.
"""

import argparse
import ctypes
from copy import deepcopy
from datetime import datetime, timedelta, timezone
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "pkg" / "ext-python"))
from ext_io import host


class PeerFailure(Exception):
    def __init__(self, status, detail=""):
        super().__init__(detail or status)
        self.status = status


class Binding:
    """Call the Python SDK directly or reach another SDK over its test bridge."""

    def __init__(self, executable):
        self.handles = {}
        if executable:
            self.process = subprocess.Popen(
                [executable], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8",
            )
        else:
            self.process = None
            self.engine = host.Engine(os.environ.get("EXT_PLEDGE_LIBRARY"))

    def apply(self, method, name, **fields):
        if self.process:
            self.process.stdin.write(json.dumps({"method": method, "name": name, "input": fields}) + "\n")
            self.process.stdin.flush()
            line = self.process.stdout.readline()
            if not line:
                raise RuntimeError("SDK bridge exited before replying")
            reply = json.loads(line)
            if reply["status"] != "ok":
                raise PeerFailure(reply["status"], reply.get("diagnostic"))
            return reply.get("result")
        try:
            if method == "open":
                if name in self.handles:
                    raise PeerFailure("invalid")
                self.handles[name] = self.engine.peer(**fields)
                return None
            handle = self.handles.get(name)
            if handle is None:
                raise PeerFailure("not_found")
            if method == "events":
                return handle.events(timeout_ms=fields["timeout_ms"], max_events=fields["max"])
            if method == "close":
                del self.handles[name]
            return getattr(handle, method)(**fields)
        except host.HostError as error:
            raise PeerFailure(error.status, str(error)) from error

    def close(self):
        if self.process:
            self.process.stdin.close()
            try:
                self.process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        else:
            for handle in self.handles.values():
                handle.close()


class Directory:
    """The peers' directory: a lib/ledger file store, one store object per operation."""

    OPERATIONS = ("peer_list", "peer_publish", "peer_withdraw")

    def __init__(self, library, path):
        lib = ctypes.CDLL(library)
        P, S, I = ctypes.POINTER, ctypes.c_size_t, ctypes.c_int
        lib.ext_ledger_open.argtypes = [ctypes.c_char_p, S, P(ctypes.c_uint64)]
        lib.ext_ledger_open.restype = I
        lib.ext_ledger_call.argtypes = [
            ctypes.c_uint64, ctypes.c_char_p, ctypes.c_char_p, S, P(ctypes.c_void_p), P(S),
        ]
        lib.ext_ledger_call.restype = I
        lib.ext_ledger_close.argtypes = [ctypes.c_uint64]
        lib.ext_ledger_close.restype = I
        lib.ext_ledger_free.argtypes = [ctypes.c_void_p]
        lib.ext_ledger_free.restype = None
        lib.ext_ledger_code_name.argtypes = [I]
        lib.ext_ledger_code_name.restype = ctypes.c_char_p
        self.lib = lib
        self.config = json.dumps({"object": "store", "backend": "file", "path": str(path)}).encode()

    def answer(self, data):
        """The answer to one peer_directory event: the operation's result, or its error."""
        operation, payload = data.get("operation"), json.dumps(data.get("input") or {}).encode()
        if operation not in self.OPERATIONS:
            return {"error": {"code": "unsupported", "message": "not a directory operation"}}
        lib, handle = self.lib, ctypes.c_uint64()
        status = lib.ext_ledger_open(self.config, len(self.config), ctypes.byref(handle))
        out, size = ctypes.c_void_p(), ctypes.c_size_t()
        if not status:
            status = lib.ext_ledger_call(handle, operation.encode(), payload, len(payload),
                                         ctypes.byref(out), ctypes.byref(size))
            result = ctypes.string_at(out, size.value) if not status and out else b"null"
            lib.ext_ledger_free(out)
            lib.ext_ledger_close(handle)
        if status:
            code = lib.ext_ledger_code_name(status).decode()
            return {"error": {"code": code, "message": "the directory refused " + operation}}
        return {"payload": json.loads(result)}


class CaseDriver:
    def __init__(self, binding, ledger, descriptor):
        self.binding = binding
        self.directory = Directory(os.environ["EXT_LEDGER_LIBRARY"], ledger)
        self.config = {}
        self.descriptor = descriptor
        contract = descriptor["contracts"][0]
        self.contract = {key: contract[key] for key in ("name", "version")}
        self.operations = {op["name"]: op for op in contract["operations"]}
        self.servers = {}
        self.clients = {}

    def pump(self, waiting=None):
        handles = dict(self.servers)
        if waiting is not None and waiting not in handles:
            handles[waiting] = None
        for name, review in handles.items():
            for event in self.binding.apply("events", name, timeout_ms=0, max=16):
                ticket, kind = event["ticket"], event["kind"]
                if not ticket:
                    continue
                if kind == "peer_directory":
                    self.binding.apply("answer", name, ticket=ticket, **self.directory.answer(event["data"]))
                elif name not in self.servers:
                    raise RuntimeError(f"unexpected native peer event {kind!r} on {name!r}")
                elif kind == "peer_review" and review == "deny":
                    self.binding.apply("answer", name, ticket=ticket,
                                       error={"code": "denied", "message": "fixture publisher denied review"})
                elif kind in ("peer_review", "peer_renew"):
                    self.binding.apply("answer", name, ticket=ticket, payload=None)
                elif kind == "peer_invoke":
                    data = event["data"]
                    request = data["request"]
                    reply = {"apiVersion": "ext.io.pc/v1", "id": request["id"]}
                    if "deadline_ms" in data and data["deadline_ms"] <= time.time_ns() // 1_000_000:
                        reply["error"] = {"code": "timeout", "message": "fixture request expired"}
                    elif request["operation"] == "blocked":
                        reply["error"] = {"code": "denied", "message": "fixture publisher denied the operation"}
                    else:
                        reply["payload"] = request.get("payload")
                    self.binding.apply("answer", name, ticket=ticket, payload=reply)
                else:
                    raise RuntimeError(f"unexpected native peer event {kind!r}")

    def wait(self, name, state):
        deadline = time.monotonic() + 7
        while True:
            self.pump(name)
            status = self.binding.apply("status", name)
            code = status.get("code", "ok")
            if type(code) is int:
                code = host.STATUS_NAMES[code]
            if status["state"] == "failed" or code not in ("ok", None):
                raise PeerFailure(code if code != "ok" else "failed")
            if status["state"] == state:
                return status
            if time.monotonic() >= deadline:
                raise PeerFailure("timeout", f"peer {name!r} did not reach {state!r}")
            time.sleep(0.01)

    def select(self, command):
        directory = "directory"
        self.binding.apply("open", directory, mode="directory", **self.config)
        try:
            selection = {
                "identity": command.get("identity", self.descriptor["identity"]),
                "contract": command.get("contract", self.contract),
            }
            for key in ("operation", "session"):
                if key in command:
                    selection[key] = command[key]
            self.binding.apply("start", directory, operation="select", selection=selection)
            row = self.wait(directory, "done")["result"]
        finally:
            self.binding.apply("close", directory)
        if command.get("review") == "deny":
            raise PeerFailure("denied")
        reviewed = self.descriptor
        if command.get("review") == "mismatched":
            reviewed = deepcopy(reviewed)
            reviewed["contracts"][0]["operations"][0]["surface"] = "wrong"
        if row["descriptor"] != reviewed:
            raise PeerFailure("mismatch")
        digest = row.pop("binding_digest")
        return {"advertisement": row, "binding_digest": digest}

    def exchange(self, name, candidate, **request):
        self.binding.apply("open", name, mode="client", **self.config, **candidate)
        try:
            self.binding.apply("start", name, timeout_ms=5000, **request)
            return self.wait(name, "done")["result"]
        finally:
            self.binding.apply("close", name)

    def connect(self, command, name):
        candidate = self.select(command)
        descriptor = self.exchange(name, candidate, operation="descriptor")
        if descriptor != candidate["advertisement"]["descriptor"]:
            raise PeerFailure("mismatch")
        return candidate

    def execute(self, command):
        action = command["action"]
        name = command.get("name")
        server, client = f"server.{name}", f"client.{name}"
        if action == "publish":
            self.binding.apply("open", server, mode="server", namespace="fixture", descriptor=self.descriptor,
                               **self.config)
            self.servers[server] = command.get("review")
            self.binding.apply("start", server)
            return {"session": self.wait(server, "ready")["advertisement"]["session"]}
        if action == "withdraw":
            self.binding.apply("stop", server)
            self.wait(server, "closed")
            del self.servers[server]
            self.binding.apply("close", server)
            return None
        if action == "discover":
            return self.connect(command, "discovery")["advertisement"]["descriptor"]
        if action == "connect":
            candidate = self.connect(command, client)
            self.clients[name] = (candidate, set(command["allowedOperations"]))
            return None
        if action == "detach":
            if name not in self.clients:
                raise PeerFailure("not_found")
            self.clients[name] = None
            return None
        if action == "call":
            return self.call(command, name, client)
        raise PeerFailure("invalid", f"unexpected action {action!r}")

    def call(self, command, name, client):
        if name not in self.clients:
            raise PeerFailure("not_found")
        session = self.clients[name]
        if session is None:
            raise PeerFailure("closed")
        candidate, allowed = session
        operation = command["operation"]
        if operation not in allowed:
            raise PeerFailure("denied")
        deadline = datetime.now(timezone.utc) + timedelta(seconds=5)
        request = {
            "apiVersion": "ext.io.pc/v1",
            "id": uuid.uuid4().hex,
            "plugin": self.descriptor["identity"],
            "contract": self.contract,
            "operation": operation,
            "deadline": deadline.isoformat(timespec="milliseconds").replace("+00:00", "Z"),
            "payload": command.get("payload"),
        }
        if "surface" in self.operations[operation]:
            request["surface"] = self.operations[operation]["surface"]
        response = self.exchange(client, candidate, operation="call", request=request)
        if response["id"] != request["id"] or response["apiVersion"] != request["apiVersion"]:
            raise PeerFailure("mismatch")
        if "error" in response:
            raise PeerFailure(response["error"]["code"], response["error"]["message"])
        return response["payload"]

    def run(self):
        while True:
            self.pump()
            if not select.select([sys.stdin], [], [], 0.01)[0]:
                continue
            line = sys.stdin.readline()
            if not line:
                break
            command = json.loads(line)
            try:
                reply = {"status": "ok", "result": self.execute(command)}
            except PeerFailure as error:
                reply = {"status": error.status, "diagnostic": str(error)}
            print(json.dumps(reply), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ledger")
    parser.add_argument("--bridge")
    args = parser.parse_args()
    binding = Binding(args.bridge)
    try:
        CaseDriver(binding, args.ledger, json.loads(os.environ["EXT_PEER_CASE_DESCRIPTOR"])).run()
    finally:
        binding.close()


if __name__ == "__main__":
    main()
