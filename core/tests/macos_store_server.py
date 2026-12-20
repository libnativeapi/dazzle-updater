"""Serve only a release index. Any package request or missing language fails the run."""

import json
import os
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer
from urllib.parse import parse_qs, urlsplit


automatic = sys.argv[2:] == ["--auto"]
channel = "beta" if automatic else "stable"


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        url = urlsplit(self.path)
        query = parse_qs(url.query)
        distribution = query.get("distribution", [""])[0]
        self.server.requests.append((url.path, distribution, self.headers.get("Accept-Language")))
        if url.path != "/index" or query.get("channel") != [channel]:
            self.send_error(400)
            return
        package = {"platform": "macos", "format": "zip", "signature": "sig",
                   "url": self.server.base + "/unexpected.zip", "size": 123}
        releases = [
            {"version": "9.0", "assets": [package]},
            {"version": "2.0", "distribution": "appstore", "assets": [package]},
            {"version": "1.0.0+26", "distribution": "testflight", "assets": []},
        ]
        if automatic:
            releases[1]["storeAppId"] = "1234567890"
            releases[2]["storeAppId"] = "OtherCode"
        data = json.dumps({"schema": 1, "channel": channel, "releases": releases}).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


with HTTPServer(("127.0.0.1", 0), Handler) as server:
    server.requests = []
    server.base = f"http://127.0.0.1:{server.server_port}"
    threading.Thread(target=server.serve_forever, daemon=True).start()
    stores = ("appstore", "testflight")
    for args in ([(store,) for store in stores] if automatic else [()]):
        subprocess.run([sys.argv[1], *args], check=True, timeout=50,
                       env=dict(os.environ, DAZZLE_STORE_TEST_URL=server.base + "/index"))
    server.shutdown()
    expected = [("/index", dist, "zh-Hans") for dist in stores
                for _ in range(1 if automatic else 2)]
    if server.requests != expected:
        sys.exit(f"Unexpected requests: {server.requests}")
