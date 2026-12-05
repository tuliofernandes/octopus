#!/usr/bin/env python3
"""Run transport tests against a disposable, loopback-only TLS server."""

import argparse
import gzip
import http.server
import os
from pathlib import Path
import ssl
import subprocess
import tempfile
import threading
import time


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        request_body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
        if self.path == "/ok" and (
            self.headers.get("Content-Type") != "application/json"
            or self.headers.get("Authorization") != "Bearer fixture-key"
            or request_body != b"{}"
        ):
            self.send_response(400)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if self.path == "/delay":
            time.sleep(3)
        if self.path == "/redirect":
            self.send_response(302)
            self.send_header("Location", "/ok")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        body = b"x" * (1024 * 1024) if self.path == "/oversize" else b'{"ok":true}'
        if self.path == "/compressed_oversize":
            body = gzip.compress(b"x" * (1024 * 1024))
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        if self.path == "/compressed_oversize":
            self.send_header("Content-Encoding", "gzip")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError, ssl.SSLError):
            pass


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--openssl", required=True)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if not args.command:
        parser.error("a test executable is required")
    with tempfile.TemporaryDirectory(prefix="octopus-web-https-") as directory:
        cert = Path(directory) / "ca.pem"
        key = Path(directory) / "key.pem"
        subprocess.run(
            [args.openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes",
             "-keyout", str(key), "-out", str(cert), "-days", "1", "-subj",
             "/CN=localhost", "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1"],
            check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
        )
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        server.daemon_threads = True
        server.socket = context.wrap_socket(server.socket, server_side=True)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        env = os.environ.copy()
        env["OCTOPUS_TEST_HTTPS_URL"] = f"https://127.0.0.1:{server.server_port}"
        env["OCTOPUS_TEST_HTTPS_CA"] = str(cert)
        try:
            return subprocess.run(args.command, env=env, check=False, timeout=20).returncode
        finally:
            server.shutdown()
            server.server_close()
            thread.join(timeout=2)


if __name__ == "__main__":
    raise SystemExit(main())
