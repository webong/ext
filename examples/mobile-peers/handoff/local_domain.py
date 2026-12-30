#!/usr/bin/env python3
"""Stand in for the developer's domain on this Mac, so the iOS example runs on the Simulator with no
domain of one's own: serve <root>/.well-known/ over HTTPS on port 443 to this machine only, and log
every request as a JSON line.

    local_domain.py <root> <cert.pem> <key.pem> <log>

The Simulator shares the Mac's network, so a name that resolves to 127.0.0.1 (handoff.localhost)
reaches it; the certificate must be one the Simulator trusts (`xcrun simctl keychain <device>
add-root-cert`). The log shows what the domain's server sees: iOS fetching the association file, and
never a request or an answer, which travel in links the apps open and are not fetched.
"""
import datetime
import http.server
import json
import ssl
import sys

root, cert, key, log = sys.argv[1:5]
LOOPBACK = ("127.0.0.1", "::1", "::ffff:127.0.0.1")


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=root, **kwargs)

    def guess_type(self, path):
        # apple-app-site-association has no extension and must be served as JSON.
        return "application/json" if "/.well-known/" in path else super().guess_type(path)

    def log_message(self, fmt, *args):
        record = {"at": datetime.datetime.now().isoformat(), "path": self.path,
                  "agent": self.headers.get("User-Agent", "") if self.headers else "", "line": fmt % args}
        with open(log, "a") as f:
            f.write(json.dumps(record) + "\n")


class Server(http.server.ThreadingHTTPServer):
    # macOS lets a process without privileges bind 443 only on the wildcard address, so it binds
    # there and answers only this machine.
    def verify_request(self, request, client_address):
        return client_address[0] in LOOPBACK


server = Server(("", 443), Handler)
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain(cert, key)
server.socket = context.wrap_socket(server.socket, server_side=True)
server.serve_forever()
