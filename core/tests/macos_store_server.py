"""Serve only a release index. Any package request or missing language fails the run."""

import json
import os
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer
from urllib.parse import parse_qs, urlsplit


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        url = urlsplit(self.path)
        query = parse_qs(url.query)
        distribution = query.get("distribution", [""])[0]
        self.server.requests.append((url.path, distribution, self.headers.get("Accept-Language")))
        if url.path != "/index" or query.get("channel") != ["stable"]:
            self.send_error(400)
            return
        package = {"platform": "macos", "format": "zip", "signature": "sig",
                   "url": self.server.base + "/unexpected.zip", "size": 123}
        releases = [
            {"version": "9.0", "assets": [package]},
            {"version": "2.0", "distribution": "appstore", "assets": [package]},
            {"version": "1.0.0+26", "distribution": "testflight", "assets": []},
        ]
        data = json.dumps({"schema": 1, "releases": releases}).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


with HTTPServer(("127.0.0.1", 0), Handler) as server:
    server.requests = []
    server.base = f"http://127.0.0.1:{server.server_port}"
    threading.Thread(target=server.serve_forever, daemon=True).start()
    subprocess.run([sys.argv[1]], check=True, timeout=50,
                   env=dict(os.environ, DAZZLE_STORE_TEST_URL=server.base + "/index"))
    server.shutdown()
    expected = [("/index", dist, "zh-Hans") for dist in ("appstore", "testflight") for _ in range(2)]
    if server.requests != expected:
        sys.exit(f"Unexpected requests: {server.requests}")
