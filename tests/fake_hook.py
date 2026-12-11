#!/usr/bin/env python3
"""fake_hook.py - a webhook receiver for the e2e tests

    fake_hook.py LOG [CERT KEY]

Prints its port, then appends each POST to LOG as a JSON line: path,
X-Cnc-Timestamp, X-Cnc-Signature, Content-Type and body. While LOG.fail
exists it answers 500. With CERT and KEY it speaks https.
"""
import http.server
import json
import os
import ssl
import sys

log = sys.argv[1]


class Hook(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        if os.path.exists(log + ".fail"):
            self.send_response(500)
            self.send_header("Content-Length", "4")
            self.end_headers()
            self.wfile.write(b"nope")
            return
        with open(log, "a") as f:
            f.write(json.dumps({"path": self.path, "ts": self.headers.get("X-Cnc-Timestamp"),
                                "sig": self.headers.get("X-Cnc-Signature"),
                                "ctype": self.headers.get("Content-Type"), "body": body.decode()}) + "\n")
        self.send_response(200)
        self.send_header("Content-Length", "2")
        self.end_headers()
        self.wfile.write(b"ok")

    def log_message(self, *a):
        pass


srv = http.server.HTTPServer(("127.0.0.1", 0), Hook)
if len(sys.argv) > 3:
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(sys.argv[2], sys.argv[3])
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
print(srv.server_address[1], flush=True)
srv.serve_forever()
