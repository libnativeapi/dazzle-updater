"""Loopback-only fixture; RFC 8032 test 2 signs the one-byte payload b'r'."""

import http.server
import json
import sys
import uuid
from urllib.parse import parse_qs, urlsplit


asset_format = "exe" if sys.argv[1] == "windows" else "zip"
asset_path = "/swift-binding-" + uuid.uuid4().hex + "." + asset_format


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        parts = urlsplit(self.path)
        query = parse_qs(parts.query)
        accept_headers = self.headers.get_all("Accept-Language") or []
        if parts.path == asset_path:
            if "zh-Hans" in accept_headers or "zh-Hant" in accept_headers:
                self.send_error(400, "installer download must not inherit Accept-Language")
                return
            body = b"r"
        elif parts.path in ("/releases.json", "/releases-large.json"):
            base = "http://127.0.0.1:" + str(self.server.server_port)
            lang = accept_headers[0] if accept_headers else ""
            channel = query.get("channel", ["stable"])[0]
            distribution = query.get("distribution", ["standalone"])[0]
            notes = {
                "zh-Hans": "## 中文更新\n\n简体中文说明",
                "en-US": "## English Update\n\nEnglish notes",
            }.get(lang, "## 更新\n\nSwift 支持")
            notes_url = base + (f"/notes/{lang}" if lang in ("zh-Hans", "en-US") else "/notes")
            if distribution == "standalone":
                announced_size = ((1 << 33) + 123) if parts.path == "/releases-large.json" else 1
                release = {
                    "version": "2.0.0", "displayVersion": "第二版",
                    "channel": channel, "distribution": "standalone",
                    "releaseNotes": notes,
                    "releaseNotesUrl": notes_url,
                    "assets": [{
                        "platform": sys.argv[1], "arch": "universal", "format": asset_format,
                        "url": base + asset_path, "size": announced_size,
                        "signature": "kqAJqfDUyrhyDoILX2QlQKKye1QWUD+Ps3YiI+vbadoIWsHkPhWZbkWPNhPQ8R2MOHsurrQwKu6wDSkWErsMAA==",
                    }],
                }
            else:
                release = {
                    "version": "1.1.0", "displayVersion": "1.1.0",
                    "channel": channel, "distribution": distribution,
                    "storeAppId": "6448123456" if distribution == "appstore" else "AbCdEf12",
                    "releaseNotes": notes,
                    "releaseNotesUrl": notes_url,
                    "assets": [],
                }
            if distribution == "testflight" and channel == "stable":
                release["version"] = "1.0.0+26"
                release["displayVersion"] = "1.0.0"
            body = json.dumps({
                "schema": 1,
                "releases": [release],
            }).encode("utf-8")
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_):
        pass


with http.server.HTTPServer(("127.0.0.1", 0), Handler) as server:
    print(server.server_port, flush=True)
    server.serve_forever()
