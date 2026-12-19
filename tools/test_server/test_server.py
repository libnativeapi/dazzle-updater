#!/usr/bin/env python3
"""HTTP contract tests plus real core integration tests. Run: make test-server-test."""

import argparse
import base64
import contextlib
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import subprocess
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest.mock import patch
from urllib.error import HTTPError
from urllib.parse import parse_qs, urlsplit
from urllib.request import Request, urlopen

import server


@contextlib.contextmanager
def running(fixture, **kwargs):
    with server.TestServer(("127.0.0.1", 0), fixture, **kwargs) as httpd:
        thread = threading.Thread(target=httpd.serve_forever, kwargs={"poll_interval": 0.02})
        thread.start()
        try:
            yield httpd
        finally:
            httpd.stopping.set()
            httpd.shutdown()
            thread.join(timeout=5)


class HttpTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.payload = b"signed package bytes\n" * 8192
        self.package = self.root / "package with spaces.zip"
        self.package.write_bytes(self.payload)
        self.key = base64.b64encode(bytes(range(32))).decode()
        self.document = {"schema": 1, "releases": [{
            "version": "2.0.0", "releaseNotes": "# Notes", "assets": [{
                "platform": "macos", "arch": "universal", "format": "zip",
                "url": "http://old-host/package%20with%20spaces.zip",
                "signature": "signature", "size": len(self.payload),
            }],
        }]}
        self.feed = self.root / "releases.json"
        self.feed.write_text(json.dumps(self.document), encoding="utf-8")
        self.fixture = server.Fixture.from_feed(self.feed, self.key)
        self.logs = patch.object(server.Handler, "log_message")
        self.logs.start()
        self.addCleanup(self.logs.stop)
        context = running(self.fixture, index_delay=0.05, download_seconds=0.05)
        self.httpd = context.__enter__()
        self.addCleanup(context.__exit__, None, None, None)
        self.base = self.httpd.base_url

    def fetch(self, path):
        return urlopen(self.base + path, timeout=5)

    def index(self, scenario):
        with self.fetch(f"/scenarios/{scenario}/releases.json") as response:
            return json.load(response)

    def asset_url(self, scenario):
        return self.index(scenario)["releases"][0]["assets"][0]["url"]

    def test_console_and_configuration(self):
        with self.fetch("/") as response:
            self.assertIn("text/html", response.headers["Content-Type"])
            self.assertIn(b"/api/scenario", response.read())
        with self.fetch("/api/state") as response:
            self.assertEqual(response.headers["Cache-Control"], "no-store")
            state = json.load(response)
        self.assertEqual(state["publicKey"], self.key)
        self.assertEqual(len(state["scenarios"]), len(server.SCENARIOS))

    def test_switch_scenario_and_preserve_checked_download(self):
        with self.fetch("/releases.json") as response:
            checked = json.load(response)
        request = Request(self.base + "/api/scenario", data=b'{"scenario":"download-500"}',
                          headers={"Content-Type": "application/json"})
        with urlopen(request, timeout=5) as response:
            self.assertEqual(json.load(response)["scenario"], "download-500")
        with self.fetch("/releases.json") as response:
            new = json.load(response)
        old_url = checked["releases"][0]["assets"][0]["url"]
        self.assertIn("/scenarios/update/", old_url)
        with urlopen(old_url, timeout=5) as response:
            self.assertEqual(response.read(), self.payload)
        with self.assertRaises(HTTPError) as raised:
            urlopen(new["releases"][0]["assets"][0]["url"], timeout=5)
        self.assertEqual(raised.exception.code, 500)
        raised.exception.close()

    def test_bad_control_requests(self):
        for body in (b"{}", b"[]", b"null", b"x", b'{"scenario":[]}', b'{"scenario":"nope"}'):
            with self.subTest(body=body), self.assertRaises(HTTPError) as raised:
                urlopen(Request(self.base + "/api/scenario", data=body), timeout=5)
            self.assertEqual(raised.exception.code, 400)
            raised.exception.close()
        with self.assertRaises(HTTPError) as raised:
            urlopen(Request(self.base + "/api/scenario", data=b'{"scenario":"update"}',
                            headers={"Origin": "https://other.example"}), timeout=5)
        self.assertEqual(raised.exception.code, 403)
        raised.exception.close()

    def test_private_files_and_unknown_routes_are_not_served(self):
        (self.root / "secret.txt").write_text("private")
        for route in ("/secret.txt", "/../secret.txt", "/scenarios/unknown/releases.json",
                      "/scenarios/update/assets/999/file.zip"):
            with self.subTest(route=route), self.assertRaises(HTTPError) as raised:
                self.fetch(route)
            self.assertEqual(raised.exception.code, 404)
            raised.exception.close()

    def test_feed_cannot_escape_its_directory(self):
        asset = self.document["releases"][0]["assets"][0]
        for path in ("/../outside.zip", "/%2e%2e/outside.zip"):
            asset["url"] = path
            self.feed.write_text(json.dumps(self.document), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "inside"):
                server.Fixture.from_feed(self.feed, self.key)

        with tempfile.TemporaryDirectory() as outside:
            target = Path(outside) / "private.zip"
            target.write_bytes(b"private")
            (self.root / "linked.zip").symlink_to(target)
            asset["url"] = "/linked.zip"
            self.feed.write_text(json.dumps(self.document), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "inside"):
                server.Fixture.from_feed(self.feed, self.key)

    def test_malformed_base_feed_has_actionable_error(self):
        for document in ([], {}, {"schema": 1, "releases": [None]},
                         {"schema": 1, "releases": [{"assets": [None]}]}):
            self.feed.write_text(json.dumps(document), encoding="utf-8")
            with self.subTest(document=document), self.assertRaises(ValueError):
                server.Fixture.from_feed(self.feed, self.key)

    def test_metadata_scenarios(self):
        self.assertEqual(self.index("no-update")["releases"], [])
        self.assertEqual(self.index("older-version")["releases"][0]["version"], "0.0.1")
        self.assertEqual(self.index("unsupported-schema")["schema"], 999)
        release = self.index("no-notes")["releases"][0]
        self.assertNotIn("releaseNotes", release)
        self.assertGreater(len(self.index("long-notes")["releases"][0]["releaseNotes"]), 4000)
        for scenario, field, value in (
            ("no-compatible-asset", "platform", "unmatched-platform"),
            ("minimum-system-version", "minimumSystemVersion", "9999.0"),
            ("unsupported-format", "format", "unsupported-test-format"),
        ):
            self.assertEqual(self.index(scenario)["releases"][0]["assets"][0][field], value)

    def test_invalid_json(self):
        with self.fetch("/scenarios/invalid-json/releases.json") as response:
            with self.assertRaises(ValueError):
                json.load(response)

    def test_http_errors(self):
        for scenario in ("index-404", "index-500", "download-404", "download-500"):
            url = (self.base + f"/scenarios/{scenario}/releases.json" if scenario.startswith("index-")
                   else self.asset_url(scenario))
            with self.subTest(scenario=scenario), self.assertRaises(HTTPError) as raised:
                urlopen(url, timeout=5)
            self.assertEqual(raised.exception.code, int(scenario[-3:]))
            raised.exception.close()

    def test_real_bytes_and_tampering(self):
        for scenario in ("update", "bad-signature", "tampered-package", "slow-download", "unknown-length"):
            with self.subTest(scenario=scenario), urlopen(self.asset_url(scenario), timeout=5) as response:
                self.assertEqual(response.headers.get("Content-Length"),
                                 None if scenario == "unknown-length" else str(len(self.payload)))
                body = response.read()
                if scenario == "tampered-package":
                    self.assertNotEqual(body, self.payload)
                    self.assertEqual(body[1:], self.payload[1:])
                else:
                    self.assertEqual(body, self.payload)

    def test_interrupted_download(self):
        with urlopen(self.asset_url("interrupted-download"), timeout=5) as response:
            with self.assertRaises(http.client.IncompleteRead) as raised:
                response.read()
            self.assertEqual(len(raised.exception.partial), len(self.payload) // 2)

    def test_redirect_from_both_index_routes_and_asset(self):
        self.httpd.scenario = "redirect"
        for route in ("/releases.json", "/scenarios/redirect/releases.json"):
            with self.fetch(route) as response:
                self.assertTrue(response.url.endswith("/resolved.json"))
                index = json.load(response)
            with urlopen(index["releases"][0]["assets"][0]["url"], timeout=5) as response:
                self.assertIn("/resolved-assets/", response.url)
                self.assertEqual(response.read(), self.payload)

    def test_remote_base_url(self):
        with running(self.fixture, base_url="http://192.0.2.1:8765") as httpd:
            index = self.fixture.index(httpd.base_url, "update")
            self.assertTrue(index["releases"][0]["assets"][0]["url"].startswith(httpd.base_url))


class CoreIntegrationTests(unittest.TestCase):
    def test_every_scenario_through_real_core(self):
        signer = server.find_core_binary("tests", "fixture_signer")
        updater = server.find_core_binary("examples/updater_example", "updater_example")
        if not signer.is_file() or not updater.is_file():
            self.skipTest("build fixture_signer and updater_example with make test-server-test")
        # The generator uses the actual host's platform/architecture, as does Updater.
        host_platform = {"Darwin": "macos", "Windows": "windows"}.get(
            server.platform.system(), "linux")
        host_format = server.default_format_for_platform(host_platform)
        args = argparse.Namespace(signer=signer, package=None, version="2.0.0", format=host_format,
                                  platform=host_platform,
                                  arch="universal", installer_arguments="")
        with tempfile.TemporaryDirectory() as directory, patch.object(server.Handler, "log_message"):
            fixture = server.Fixture.generate(args, Path(directory))
            with running(fixture, index_delay=0.02, download_seconds=0.05) as httpd:
                errors = {"invalid-json": "invalid-index", "unsupported-schema": "invalid-index",
                          "index-404": "network", "index-500": "network",
                          "download-404": "network", "download-500": "network",
                          "interrupted-download": "network", "bad-signature": "signature",
                          "tampered-package": "signature",
                          "unsupported-format": "unsupported-format"}
                no_update = {"no-update", "older-version", "no-compatible-asset", "minimum-system-version"}
                for scenario in server.SCENARIOS:
                    with self.subTest(scenario=scenario):
                        command = [str(updater), f"{httpd.base_url}/scenarios/{scenario}/releases.json",
                                   fixture.public_key, "1.0.0"]
                        result = subprocess.run(command, capture_output=True, text=True, timeout=15)
                        output = result.stdout + result.stderr
                        if scenario in errors:
                            self.assertEqual(result.returncode, 1, output)
                            self.assertIn(f"failed: {errors[scenario]}:", output)
                            if scenario == "unsupported-format":
                                self.assertIn("check failed: unsupported-format:", output)
                                self.assertNotIn("downloaded and signature verified", output)
                        else:
                            self.assertEqual(result.returncode, 0, output)
                            self.assertIn("up to date" if scenario in no_update
                                          else "downloaded and signature verified", output)

    def test_accept_language_channel_distribution_and_store_over_real_http(self):
        signer = server.find_core_binary("tests", "fixture_signer")
        updater = server.find_core_binary("examples/updater_example", "updater_example")
        if not signer.is_file() or not updater.is_file():
            self.skipTest("build fixture_signer and updater_example with make test-server-test")

        host_platform = {"Darwin": "macos", "Windows": "windows"}.get(
            server.platform.system(), "linux")
        host_format = server.default_format_for_platform(host_platform)
        args = argparse.Namespace(signer=signer, package=None, version="2.0.0", format=host_format,
                                  platform=host_platform, arch="universal", installer_arguments="")
        recorded = []

        with tempfile.TemporaryDirectory() as directory:
            fixture = server.Fixture.generate(args, Path(directory))
            asset_bytes = fixture.assets["0"].read_bytes()
            signature = fixture.document["releases"][0]["assets"][0]["signature"]

            class DynamicHandler(BaseHTTPRequestHandler):
                def log_message(self, *_):
                    pass

                def do_GET(self):
                    parts = urlsplit(self.path)
                    query = parse_qs(parts.query)
                    accept_headers = self.headers.get_all("Accept-Language") or []
                    recorded.append({
                        "path": parts.path,
                        "query": query,
                        "accept_headers": accept_headers,
                    })
                    if parts.path == "/releases/index.json":
                        lang = accept_headers[0] if accept_headers else ""
                        channel = query.get("channel", ["stable"])[0]
                        distribution = query.get("distribution", ["standalone"])[0]
                        notes = {
                            "zh-Hans": "## 中文说明\n\n简体中文更新日志",
                            "zh-Hant": "## 繁體說明\n\n繁體中文更新日誌",
                            "en-US": "## English Notes\n\nEnglish changelog",
                        }.get(lang, "## Default Notes")
                        notes_url = f"https://example.com/notes/{lang or 'default'}"
                        base = f"http://127.0.0.1:{self.server.server_port}"
                        if distribution == "standalone":
                            release = {
                                "version": "2.0.0",
                                "channel": channel,
                                "distribution": "standalone",
                                "releaseNotes": notes,
                                "releaseNotesUrl": notes_url,
                                "assets": [{
                                    "platform": host_platform,
                                    "arch": "universal",
                                    "format": host_format,
                                    "url": base + f"/pkg/update.{host_format}",
                                    "size": len(asset_bytes),
                                    "signature": signature,
                                }],
                            }
                        else:
                            release = {
                                "version": "1.1.0",
                                "channel": channel,
                                "distribution": distribution,
                                "storeAppId": "6448123456" if distribution == "appstore" else (
                                    "9NBLGGH4NNS1" if distribution == "msstore" else "AbCdEf12"
                                ),
                                "releaseNotes": notes,
                                "releaseNotesUrl": notes_url,
                                "assets": [],
                            }
                        body = json.dumps({"schema": 1, "releases": [release]}).encode("utf-8")
                        self.send_response(200)
                        self.send_header("Content-Type", "application/json; charset=utf-8")
                        self.send_header("Content-Length", str(len(body)))
                        self.end_headers()
                        self.wfile.write(body)
                    elif parts.path == f"/pkg/update.{host_format}":
                        self.send_response(200)
                        self.send_header("Content-Type", "application/octet-stream")
                        self.send_header("Content-Length", str(len(asset_bytes)))
                        self.end_headers()
                        self.wfile.write(asset_bytes)
                    else:
                        self.send_error(404)

            with ThreadingHTTPServer(("127.0.0.1", 0), DynamicHandler) as httpd:
                thread = threading.Thread(target=httpd.serve_forever, kwargs={"poll_interval": 0.02})
                thread.start()
                try:
                    base = f"http://127.0.0.1:{httpd.server_port}"
                    index_url = f"{base}/releases/index.json"

                    # 1. Standalone with Accept-Language: zh-Hans -> index gets header once,
                    #    same-origin installer download does NOT inherit zh-Hans.
                    result = subprocess.run(
                        [str(updater), index_url, fixture.public_key, "1.0.0",
                         "--channel", "beta", "--distribution", "standalone",
                         "--accept-language", "zh-Hans"],
                        capture_output=True, text=True, timeout=15,
                    )
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertIn("简体中文更新日志", result.stdout)
                    self.assertIn("https://example.com/notes/zh-Hans", result.stdout)
                    self.assertIn("downloaded and signature verified", result.stdout)

                    index_req, pkg_req = recorded[0], recorded[1]
                    self.assertEqual(index_req["query"], {"channel": ["beta"], "distribution": ["standalone"]})
                    self.assertEqual(index_req["accept_headers"], ["zh-Hans"])
                    self.assertNotIn("zh-Hans", pkg_req["accept_headers"])

                    # 2. Same URL with en-US returns English notes without stale cache reuse.
                    recorded.clear()
                    result = subprocess.run(
                        [str(updater), index_url, fixture.public_key, "1.0.0",
                         "--channel", "beta", "--distribution", "standalone",
                         "--accept-language", "en-US"],
                        capture_output=True, text=True, timeout=15,
                    )
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertIn("English changelog", result.stdout)
                    self.assertIn("https://example.com/notes/en-US", result.stdout)
                    self.assertEqual(recorded[0]["accept_headers"], ["en-US"])

                    # 3. Store distributions with assets: [] perform zero downloads and report open-store.
                    for dist, expected_url in (
                        ("appstore", "https://apps.apple.com/app/id6448123456"),
                        ("msstore", "https://apps.microsoft.com/detail/9NBLGGH4NNS1"),
                        ("testflight", "https://testflight.apple.com/join/AbCdEf12"),
                    ):
                        recorded.clear()
                        result = subprocess.run(
                            [str(updater), index_url, "", "1.0.0",
                             "--channel", "beta" if dist == "testflight" else "stable",
                             "--distribution", dist, "--accept-language", "zh-Hant"],
                            capture_output=True, text=True, timeout=15,
                        )
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertIn("action=open-store", result.stdout)
                        self.assertIn(expected_url, result.stdout)
                        self.assertIn("繁體中文更新日誌", result.stdout)
                        self.assertEqual(len(recorded), 1)
                        self.assertEqual(recorded[0]["path"], "/releases/index.json")
                        self.assertEqual(recorded[0]["accept_headers"], ["zh-Hant"])
                finally:
                    httpd.shutdown()
                    thread.join(timeout=5)

    def test_resumable_download_206_200_416_resource_change_and_restart(self):
        signer = server.find_core_binary("tests", "fixture_signer")
        updater = server.find_core_binary("examples/updater_example", "updater_example")
        if not signer.is_file() or not updater.is_file():
            self.skipTest("build fixture_signer and updater_example with make test-server-test")

        host_platform = {"Darwin": "macos", "Windows": "windows"}.get(
            server.platform.system(), "linux")
        host_format = server.default_format_for_platform(host_platform)

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            keys = dict(line.split(" ", 1) for line in subprocess.check_output(
                [str(signer), "gen-key"], text=True).splitlines())

            def make_signed(name, payload):
                path = root / name
                path.write_bytes(payload)
                sig = subprocess.check_output(
                    [str(signer), "sign", keys["secret"], str(path)], text=True).strip()
                return payload, sig

            payload_main, sig_main = make_signed("main.bin", b"A1B2C3D4" * (64 * 1024))  # 512 KiB
            payload_small, sig_small = make_signed("small.bin", b"Z9Y8X7W6" * (25 * 1024))  # 200 KiB
            stale_bytes = b"STALE_EDGE_DATA!" * (24 * 1024)  # 384 KiB

            state = {
                "mode": "drop_all",
                "etag": '"pkg-v1"',
                "payload": payload_main,
                "sig": sig_main,
                "version": "2.1.0",
                "accept_ranges": True,
                "cut_at": 200 * 1024,
                "requests": [],
            }

            class ResumeHandler(BaseHTTPRequestHandler):
                protocol_version = "HTTP/1.1"

                def log_message(self, *_):
                    pass

                def do_GET(self):
                    path = urlsplit(self.path).path
                    base = f"http://127.0.0.1:{self.server.server_port}"
                    if path == "/releases.json":
                        doc = {"schema": 1, "releases": [{
                            "version": state["version"],
                            "assets": [{
                                "platform": host_platform,
                                "arch": "universal",
                                "format": host_format,
                                "url": f"{base}/pkg/{state['mode']}.{host_format}",
                                "size": 0 if state["mode"] == "unknown_len" else len(state["payload"]),
                                "signature": state["sig"],
                            }],
                        }]}
                        body = json.dumps(doc).encode("utf-8")
                        self.send_response(200)
                        self.send_header("Content-Type", "application/json")
                        self.send_header("Content-Length", str(len(body)))
                        self.send_header("Connection", "close")
                        self.end_headers()
                        self.wfile.write(body)
                        return

                    req_info = {
                        "path": path,
                        "range": self.headers.get("Range"),
                        "if_range": self.headers.get("If-Range"),
                        "sent": 0,
                        "status": 0,
                    }
                    state["requests"].append(req_info)
                    mode = state["mode"]

                    if mode == "perm_404":
                        req_info["status"] = 404
                        self.send_response(404)
                        self.send_header("Content-Length", "0")
                        self.send_header("Connection", "close")
                        self.end_headers()
                        return

                    if mode == "bad_sig":
                        body = b"X" * len(state["payload"])
                        req_info["status"] = 200
                        req_info["sent"] = len(body)
                        self.send_response(200)
                        self.send_header("Content-Length", str(len(body)))
                        self.send_header("Connection", "close")
                        self.end_headers()
                        self.wfile.write(body)
                        return

                    if mode == "unknown_len":
                        body = state["payload"]
                        req_info["status"] = 200
                        req_info["sent"] = len(body)
                        self.send_response(200)
                        self.send_header("Connection", "close")
                        self.end_headers()
                        self.wfile.write(body)
                        return

                    # Special modes simulating drop-then-recover or 416/200 transitions.
                    body = state["payload"]
                    etag = state["etag"]
                    drop_now = False
                    cut_at = state["cut_at"]
                    force_416 = False

                    if mode == "cross_proc_p1":
                        drop_now = True
                    elif mode == "cross_proc_p2":
                        drop_now = False
                    elif mode == "resource_change":
                        if len(state["requests"]) == 1:
                            body = stale_bytes
                            etag = '"stale-v0"'
                            drop_now = True
                            cut_at = 150 * 1024
                        else:
                            body = payload_main
                            etag = '"fresh-v1"'
                    elif mode == "recover_416":
                        if len(state["requests"]) == 1:
                            body = stale_bytes  # 384 KiB
                            etag = '"oversized-stale"'
                            drop_now = True
                            cut_at = 300 * 1024  # larger than payload_small (200 KiB)
                        else:
                            body = payload_small
                            etag = '"real-small"'
                            force_416 = bool(req_info["range"])
                    elif mode == "no_range_support":
                        if len(state["requests"]) == 1:
                            drop_now = True
                            cut_at = 100 * 1024

                    range_header = req_info["range"]
                    if_range = req_info["if_range"]
                    start = 0
                    use_206 = False

                    if range_header and range_header.startswith("bytes=") and range_header.endswith("-"):
                        requested = int(range_header[6:-1])
                        if force_416 or requested >= len(body):
                            req_info["status"] = 416
                            self.send_response(416)
                            self.send_header("Content-Range", f"bytes */{len(body)}")
                            self.send_header("Content-Length", "0")
                            self.send_header("Connection", "close")
                            self.end_headers()
                            return
                        if state["accept_ranges"] and (not if_range or if_range == etag):
                            start = requested
                            use_206 = True

                    chunk = body[start:]
                    req_info["status"] = 206 if use_206 else 200
                    self.send_response(req_info["status"])
                    if state["accept_ranges"]:
                        self.send_header("Accept-Ranges", "bytes")
                    if etag:
                        self.send_header("ETag", etag)
                    if use_206:
                        self.send_header("Content-Range",
                                         f"bytes {start}-{len(body) - 1}/{len(body)}")
                    self.send_header("Content-Length", str(len(chunk)))
                    self.send_header("Connection", "close")
                    self.end_headers()

                    if drop_now:
                        partial = chunk[:min(cut_at, len(chunk))]
                        req_info["sent"] = len(partial)
                        self.wfile.write(partial)
                        self.wfile.flush()
                        # Let the client HTTP stack consume the partial body before TCP FIN.
                        time.sleep(0.05)
                        return
                    req_info["sent"] = len(chunk)
                    self.wfile.write(chunk)
                    self.wfile.flush()

            httpd = ThreadingHTTPServer(("127.0.0.1", 0), ResumeHandler)
            thread = threading.Thread(target=httpd.serve_forever, kwargs={"poll_interval": 0.02})
            thread.start()
            try:
                index_url = f"http://127.0.0.1:{httpd.server_port}/releases.json"

                def run_updater():
                    return subprocess.run(
                        [str(updater), index_url, keys["public"], "1.0.0"],
                        capture_output=True, text=True, timeout=20,
                    )

                # 1. Cross-process restart + 206 resume:
                # Process 1 fails after exhausting retries, leaving partial bytes on disk.
                state.update(mode="cross_proc_p1", version="2.1.0", payload=payload_main,
                             sig=sig_main, etag='"pkg-v1"', accept_ranges=True,
                             cut_at=64 * 1024, requests=[])
                # Same URL across both processes so asset_key matches:
                # use a fixed path by keeping mode name constant in URL via version bump.
                # To ensure identical URL between process 1 & 2, run cross_proc_p1 then
                # flip only drop_now via mode? Even simpler: keep URL path identical!
                state["mode"] = "cross_proc_p1"
                r1 = run_updater()
                self.assertEqual(r1.returncode, 1, r1.stdout + r1.stderr)
                self.assertIn("download failed: network:", r1.stdout + r1.stderr)
                self.assertTrue(len(state["requests"]) >= 2)
                # Subsequent retries inside Process 1 already resumed with Range!
                self.assertTrue(any(r["status"] == 206 for r in state["requests"][1:]),
                                state["requests"])

                # Now simulate fresh process restart on the EXACT same URL (mode stays cross_proc_p1
                # in URL, but we toggle cut_at > len so server finishes on the ranged request).
                state["requests"].clear()
                state["cut_at"] = len(payload_main) + 1  # full remaining bytes
                r2 = run_updater()
                self.assertEqual(r2.returncode, 0, r2.stdout + r2.stderr)
                self.assertIn("downloaded and signature verified", r2.stdout)
                self.assertEqual(len(state["requests"]), 1, state["requests"])
                self.assertEqual(state["requests"][0]["status"], 206)
                self.assertEqual(state["requests"][0]["if_range"], '"pkg-v1"')
                self.assertIsNotNone(state["requests"][0]["range"])
                self.assertLess(state["requests"][0]["sent"], len(payload_main))

                # 2. Resource changed on server (If-Range mismatch -> HTTP 200 full fallback).
                state.update(mode="resource_change", version="2.2.0", payload=payload_main,
                             sig=sig_main, etag='"fresh-v1"', accept_ranges=True,
                             cut_at=150 * 1024, requests=[])
                r = run_updater()
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertEqual(len(state["requests"]), 2, state["requests"])
                self.assertEqual(state["requests"][1]["if_range"], '"stale-v0"')
                self.assertEqual(state["requests"][1]["status"], 200)
                self.assertEqual(state["requests"][1]["sent"], len(payload_main))

                # 3. HTTP 416 recovery: oversized partial -> 416 -> client restarts from 0 (200).
                state.update(mode="recover_416", version="2.3.0", payload=payload_small,
                             sig=sig_small, etag='"real-small"', accept_ranges=True,
                             cut_at=300 * 1024, requests=[])
                r = run_updater()
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                statuses = [req["status"] for req in state["requests"]]
                self.assertEqual(statuses, [200, 416, 200], state["requests"])
                self.assertIsNone(state["requests"][2]["range"])

                # 4. No Accept-Ranges: bytes -> never sends Range on retry.
                state.update(mode="no_range_support", version="2.4.0", payload=payload_small,
                             sig=sig_small, etag='"no-range"', accept_ranges=False,
                             cut_at=100 * 1024, requests=[])
                r = run_updater()
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertEqual(len(state["requests"]), 2, state["requests"])
                self.assertIsNone(state["requests"][1]["range"])

                # 5. Permanent 404 and signature failure stop immediately (exactly 1 request).
                state.update(mode="perm_404", version="2.5.0", payload=payload_small,
                             sig=sig_small, requests=[])
                r = run_updater()
                self.assertEqual(r.returncode, 1)
                self.assertEqual(len(state["requests"]), 1, state["requests"])

                state.update(mode="bad_sig", version="2.6.0", payload=payload_small,
                             sig=sig_small, requests=[])
                r = run_updater()
                self.assertEqual(r.returncode, 1)
                self.assertIn("download failed: signature:", r.stdout + r.stderr)
                self.assertEqual(len(state["requests"]), 1, state["requests"])

                # 6. Unknown Content-Length completes and verifies cleanly.
                state.update(mode="unknown_len", version="2.7.0", payload=payload_small,
                             sig=sig_small, requests=[])
                r = run_updater()
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertIn("downloaded and signature verified", r.stdout)
            finally:
                httpd.shutdown()
                thread.join(timeout=5)
                httpd.server_close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
