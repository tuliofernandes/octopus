#!/usr/bin/env python3
"""Run transport tests against a disposable, loopback-only TLS server."""

import argparse
import gzip
import http.server
import json
import os
from pathlib import Path
import ssl
import subprocess
import tempfile
import threading
import time
import urllib.parse


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_GET(self):
        request = urllib.parse.urlsplit(self.path)
        path = request.path
        lite = path in ("/lite", "/lite/")
        if (
            self.headers.get("Accept") != ("text/html" if lite else "application/json, text/html;q=0.9")
            or (not lite and self.headers.get("Accept-Language") != "en")
            or self.headers.get("User-Agent") != "Octopus/1.0"
            or self.headers.get("Authorization") is not None
            or int(self.headers.get("Content-Length", "0")) != 0
        ):
            self.send_response(400)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if path == "/delay":
            time.sleep(3)
        if path in ("/retry_after", "/retry_after_duplicate", "/retry_after_long"):
            self.send_response(429)
            if path == "/retry_after":
                self.send_header("Retry-After", "120")
            elif path == "/retry_after_duplicate":
                self.send_header("Retry-After", "120")
                self.send_header("Retry-After", "invalid value")
            else:
                self.send_header("Retry-After", "9" * 1024)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if path == "/redirect":
            self.send_response(302)
            self.send_header("Location", "/ok")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        body = b"x" * (1024 * 1024) if path == "/oversize" else b'{"ok":true}'
        if path == "/echo":
            query = urllib.parse.parse_qs(request.query)
            body = json.dumps({"query": query.get("q", [""])[0]}).encode("utf-8")
        if lite:
            query = urllib.parse.parse_qs(request.query)
            if not query.get("q"):
                self.send_response(400)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            body = (
                '<html><body><table><tr><td><a class="result-link" '
                'href="https://fixture.invalid/evidence">Fixture evidence</a></td></tr>'
                '<tr><td class="result-snippet">Fixture Lite evidence 731 &amp; UTF-8.</td>'
                '</tr></table></body></html>'
            ).encode("utf-8")
            if response_fixture := os.environ.get("OCTOPUS_TEST_DDG_RESPONSE"):
                body = Path(response_fixture).read_bytes()
        if path == "/compressed_oversize":
            body = gzip.compress(b"x" * (1024 * 1024))
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8" if lite else "application/json")
        if path == "/compressed_oversize":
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
        env["OCTOPUS_TEST_HTTPS_URL"] = f"https://localhost:{server.server_port}"
        env["OCTOPUS_TEST_HTTPS_CA"] = str(cert)
        try:
            return subprocess.run(args.command, env=env, check=False, timeout=20).returncode
        finally:
            server.shutdown()
            server.server_close()
            thread.join(timeout=2)


if __name__ == "__main__":
    raise SystemExit(main())
