#!/usr/bin/env python3
"""The user's service, played on the Mac for the mobile peers examples on iOS and Android.

Apps of different vendors share nothing on an iPhone, so when app B isn't running, app A reaches it
through a service the user signed up to and both apps know. This is a stand-in for that service:

- an app registers its public key and, if it can be woken, its push token;
- an app looks up another app's public key;
- an app leaves a sealed message in another app's inbox, and the service wakes that app with a push;
- an app takes the messages waiting in its own inbox.

Messages are Ext handoff envelopes sealed to the recipient's key, so the service carries ciphertext
and learns only who wrote to whom. It wakes an app the way the device given allows:

- --simulator UDID: `xcrun simctl push` on that iOS Simulator. A real service sends the push through
  APNs with the app's token and its team's key.
- --adb SERIAL: on that Android emulator or device, what a high-priority FCM data message does: it
  exempts the app from Doze for a few seconds (`cmd deviceidle tempwhitelist`) and delivers a
  broadcast to the app's package (`dev.ext.relay.WAKE`), which stands in for
  FirebaseMessagingService.onMessageReceived. A real service sends it through FCM with the app's
  registration token and its project's credentials.

Not a service to deploy: it keeps everything in memory, admits any app that registers first, and
serves plain HTTP on the loopback interface. A real one authenticates the app and the user (an
account, App Attest), and serves HTTPS.

Usage: relay.py --port PORT [--simulator UDID | --adb SERIAL [--adb-path ADB]] [--log FILE]
"""
import argparse
import json
import re
import secrets
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MAX_BODY = 64 * 1024
MAX_INBOX = 64
TTL_SECONDS = 600
APP = re.compile(r"^[A-Za-z0-9.-]{1,128}$")
# The Simulator delivers `simctl push` only with something to show; a device takes a silent push,
# {"aps":{"content-available":1}}, sent as apns-push-type background.
WAKE = {"aps": {"alert": {"title": "New request", "body": "An app left you a request"}, "content-available": 1}}
# How long a high-priority FCM message lets the app use the network in Doze. FCM's own allowance is
# a few seconds and not documented exactly; ten is in its range.
ANDROID_ALLOWANCE_MS = 10_000
ANDROID_WAKE = "dev.ext.relay.WAKE"


class Relay:
    def __init__(self, simulator, adb, adb_path, log):
        self.lock = threading.Lock()
        self.apps = {}
        self.inboxes = {}
        self.simulator = simulator
        self.adb = adb
        self.adb_path = adb_path
        self.log = log

    def record(self, event):
        print("relay:", json.dumps(event, sort_keys=True), flush=True)
        if self.log:
            with self.lock, open(self.log, "a") as f:
                f.write(json.dumps(event, sort_keys=True) + "\n")

    def wake(self, app, token):
        if self.adb:
            return self.wake_android(app, token)
        if not self.simulator:
            self.record({"event": "wake", "app": app, "sent": False})
            return
        with tempfile.NamedTemporaryFile("w", suffix=".apns", delete=False) as f:
            json.dump(WAKE, f)
        result = subprocess.run(["xcrun", "simctl", "push", self.simulator, app, f.name],
                                capture_output=True, text=True, timeout=30)
        self.record({"event": "wake", "app": app, "token": token[:8], "sent": result.returncode == 0})

    def wake_android(self, app, token):
        adb = [self.adb_path, "-s", self.adb, "shell"]
        allowed = subprocess.run(adb + ["cmd", "deviceidle", "tempwhitelist", "-d", str(ANDROID_ALLOWANCE_MS), app],
                                 capture_output=True, text=True, timeout=30)
        # -p names the package, which Android 8 and later require of a broadcast to a receiver
        # declared in a manifest. Like FCM, it reaches no force-stopped app.
        sent = subprocess.run(adb + ["am", "broadcast", "-a", ANDROID_WAKE, "-p", app],
                              capture_output=True, text=True, timeout=30)
        delivered = sent.returncode == 0 and "Broadcast completed" in sent.stdout
        self.record({"event": "wake", "app": app, "token": token[:8], "sent": delivered,
                     "allowlisted": allowed.returncode == 0})


class Handler(BaseHTTPRequestHandler):
    relay = None

    def log_message(self, *args):
        pass

    def reply(self, status, body=None):
        data = json.dumps(body if body is not None else {}).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def body(self):
        n = int(self.headers.get("Content-Length") or 0)
        if n <= 0 or n > MAX_BODY:
            return None
        try:
            value = json.loads(self.rfile.read(n))
        except ValueError:
            return None
        return value if isinstance(value, dict) else None

    def secret_of(self, app):
        entry = self.relay.apps.get(app)
        given = (self.headers.get("Authorization") or "").removeprefix("Bearer ")
        return entry is not None and secrets.compare_digest(entry["secret"], given)

    def route(self):
        parts = self.path.strip("/").split("/")
        if len(parts) >= 2 and parts[0] == "v1":
            return parts[1:]
        return []

    def do_POST(self):
        r = self.relay
        parts = self.route()
        body = self.body()
        if body is None:
            return self.reply(400, {"error": "invalid"})
        if parts == ["register"]:
            app, key, token = body.get("app"), body.get("publicKey"), body.get("pushToken")
            if not isinstance(app, str) or not APP.match(app) or not isinstance(key, str) or len(key) != 87:
                return self.reply(400, {"error": "invalid"})
            with r.lock:
                known = r.apps.get(app)
                # The first registration claims the name; later ones must carry its secret.
                if known is not None and not self.secret_of(app):
                    return self.reply(403, {"error": "denied"})
                secret = known["secret"] if known else secrets.token_urlsafe(32)
                r.apps[app] = {"publicKey": key, "pushToken": token if isinstance(token, str) else None,
                               "secret": secret}
            r.record({"event": "register", "app": app, "pushable": isinstance(token, str)})
            return self.reply(200, {"secret": secret})
        if len(parts) == 3 and parts[0] == "apps" and parts[2] == "inbox":
            to, sender, envelope = parts[1], body.get("from"), body.get("envelope")
            if not isinstance(sender, str) or not isinstance(envelope, dict):
                return self.reply(400, {"error": "invalid"})
            with r.lock:
                if not self.secret_of(sender):
                    return self.reply(403, {"error": "denied"})
                if to not in r.apps:
                    return self.reply(404, {"error": "not_found"})
                inbox = [m for m in r.inboxes.get(to, []) if m["at"] > time.time() - TTL_SECONDS]
                if len(inbox) >= MAX_INBOX:
                    return self.reply(429, {"error": "busy"})
                inbox.append({"from": sender, "envelope": envelope, "at": time.time()})
                r.inboxes[to] = inbox
                token = r.apps[to]["pushToken"]
            # What the service holds: who wrote to whom, and an envelope it cannot open.
            r.record({"event": "message", "from": sender, "to": to, "envelope": envelope})
            if token:
                threading.Thread(target=r.wake, args=(to, token), daemon=True).start()
            return self.reply(202, {"woken": bool(token)})
        return self.reply(404, {"error": "not_found"})

    def do_GET(self):
        r = self.relay
        parts = self.route()
        if len(parts) == 3 and parts[0] == "apps" and parts[2] == "key":
            with r.lock:
                entry = r.apps.get(parts[1])
            if entry is None:
                return self.reply(404, {"error": "not_found"})
            return self.reply(200, {"publicKey": entry["publicKey"]})
        if len(parts) == 3 and parts[0] == "apps" and parts[2] == "inbox":
            app = parts[1]
            with r.lock:
                if not self.secret_of(app):
                    return self.reply(403, {"error": "denied"})
                waiting = [m for m in r.inboxes.pop(app, []) if m["at"] > time.time() - TTL_SECONDS]
            return self.reply(200, {"messages": [{"from": m["from"], "envelope": m["envelope"]} for m in waiting]})
        return self.reply(404, {"error": "not_found"})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--simulator")
    parser.add_argument("--adb")
    parser.add_argument("--adb-path", default="adb")
    parser.add_argument("--log")
    args = parser.parse_args()
    if args.simulator and args.adb:
        parser.error("--simulator and --adb wake different devices; give one")
    Handler.relay = Relay(args.simulator, args.adb, args.adb_path, args.log)
    server = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    print(f"relay: listening on 127.0.0.1:{args.port}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
