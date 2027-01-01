#!/usr/bin/env python3
"""End-to-end and unit test suite for the dazzle-updater release CLI."""

from __future__ import annotations

import base64
import functools
import http.server
import json
import os
import platform
import stat
import subprocess
import sys
import tempfile
import threading
import unittest
import zipfile
from pathlib import Path


CLI_PATH = ""
UPDATER_EXAMPLE_PATH = ""


def host_platform_and_format() -> tuple[str, str, str]:
    sys_name = platform.system().lower()
    machine = platform.machine().lower()
    if machine in ("arm64", "aarch64"):
        arch = "arm64"
    elif machine in ("x86_64", "amd64"):
        arch = "x64"
    elif machine in ("i386", "i686", "x86"):
        arch = "x86"
    else:
        arch = "x64"

    if sys_name == "darwin":
        return ("macos", arch, "zip")
    if sys_name == "linux":
        return ("linux", arch, "zip")
    if sys_name == "windows":
        return ("windows", arch, "exe")
    return (sys_name, arch, "zip")


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format: str, *args: object) -> None:
        pass


class DazzleUpdaterCliTests(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="dazzle-cli-test-")
        self.tmp = Path(self._tmp.name)

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def run_cli(
        self,
        args: list[str],
        *,
        env_extra: dict[str, str] | None = None,
        stdin_text: str | None = None,
    ) -> subprocess.CompletedProcess[str]:
        env = os.environ.copy()
        env.pop("DAZZLE_UPDATER_PRIVATE_KEY", None)
        if env_extra:
            env.update(env_extra)
        return subprocess.run(
            [CLI_PATH, *args],
            input=stdin_text,
            text=True,
            capture_output=True,
            env=env,
            timeout=30,
        )

    def make_dummy_zip(self, path: Path, payload_size: int = 200_000) -> Path:
        path.parent.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_STORED) as zf:
            zf.writestr("App/version.txt", "2.0.0\n")
            zf.writestr("App/payload.bin", bytes((i * 37 + 13) & 0xFF for i in range(payload_size)))
        return path

    def make_dummy_file(self, path: Path, content: bytes) -> Path:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
        return path

    def test_keygen_permissions_and_overwrite_protection(self) -> None:
        priv = self.tmp / "keys" / "signing.key"
        pub = self.tmp / "keys" / "signing.pub"

        res = self.run_cli(["keygen", "--private-key-out", str(priv), "--public-key-out", str(pub)])
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertTrue(priv.is_file())
        self.assertTrue(pub.is_file())

        secret_b64 = priv.read_text(encoding="utf-8").strip()
        pub_b64 = pub.read_text(encoding="utf-8").strip()
        self.assertEqual(res.stdout.strip(), pub_b64)
        self.assertEqual(len(base64.b64decode(secret_b64)), 64)
        self.assertEqual(len(base64.b64decode(pub_b64)), 32)
        self.assertNotIn(secret_b64, res.stdout)
        self.assertNotIn(secret_b64, res.stderr)

        if os.name != "nt":
            mode = stat.S_IMODE(os.stat(priv).st_mode)
            self.assertEqual(mode, 0o600, f"expected 0600, got {oct(mode)}")

        # Refuses overwrite without --force.
        res_refuse = self.run_cli(["keygen", "--private-key-out", str(priv)])
        self.assertNotEqual(res_refuse.returncode, 0)
        self.assertEqual(priv.read_text(encoding="utf-8").strip(), secret_b64)

        # Overwrites with --force and --json still omits private key.
        res_force = self.run_cli(["keygen", "--private-key-out", str(priv), "--force", "--json"])
        self.assertEqual(res_force.returncode, 0, res_force.stderr)
        new_secret = priv.read_text(encoding="utf-8").strip()
        self.assertNotEqual(new_secret, secret_b64)
        self.assertNotIn(new_secret, res_force.stdout)
        self.assertNotIn(new_secret, res_force.stderr)
        parsed = json.loads(res_force.stdout)
        self.assertIn("publicKey", parsed)
        self.assertNotIn("privateKey", parsed)
        self.assertNotIn("secretKey", parsed)

    def test_pubkey_and_key_injection_modes(self) -> None:
        priv = self.tmp / "signing.key"
        res_gen = self.run_cli(["keygen", "--private-key-out", str(priv)])
        self.assertEqual(res_gen.returncode, 0, res_gen.stderr)
        expected_pub = res_gen.stdout.strip()
        secret_b64 = priv.read_text(encoding="utf-8").strip()

        # Default env var.
        r1 = self.run_cli(["pubkey"], env_extra={"DAZZLE_UPDATER_PRIVATE_KEY": secret_b64})
        self.assertEqual(r1.returncode, 0, r1.stderr)
        self.assertEqual(r1.stdout.strip(), expected_pub)

        # Custom env var.
        r2 = self.run_cli(
            ["pubkey", "--key-env", "MY_CI_SIGN_KEY"],
            env_extra={"MY_CI_SIGN_KEY": secret_b64},
        )
        self.assertEqual(r2.returncode, 0, r2.stderr)
        self.assertEqual(r2.stdout.strip(), expected_pub)

        # Key file.
        r3 = self.run_cli(["pubkey", "--key-file", str(priv)])
        self.assertEqual(r3.returncode, 0, r3.stderr)
        self.assertEqual(r3.stdout.strip(), expected_pub)

        # Stdin.
        r4 = self.run_cli(["pubkey", "--key-stdin"], stdin_text=secret_b64 + "\n")
        self.assertEqual(r4.returncode, 0, r4.stderr)
        self.assertEqual(r4.stdout.strip(), expected_pub)

        # 32-byte raw seed compatibility.
        raw_seed = base64.b64decode(secret_b64)[:32]
        seed_b64 = base64.b64encode(raw_seed).decode("ascii")
        r5 = self.run_cli(["pubkey", "--key-stdin"], stdin_text=seed_b64)
        self.assertEqual(r5.returncode, 0, r5.stderr)
        self.assertEqual(r5.stdout.strip(), expected_pub)

        # Corrupted public half in 64-byte key must be rejected.
        bad_raw = bytearray(base64.b64decode(secret_b64))
        bad_raw[40] ^= 0xFF
        bad_b64 = base64.b64encode(bytes(bad_raw)).decode("ascii")
        r_bad = self.run_cli(["pubkey", "--key-stdin"], stdin_text=bad_b64)
        self.assertNotEqual(r_bad.returncode, 0)

        # Multiple key sources rejected.
        r_multi = self.run_cli(["pubkey", "--key-file", str(priv), "--key-stdin"], stdin_text=secret_b64)
        self.assertEqual(r_multi.returncode, 2)

    def test_sign_and_verify_roundtrip_and_tamper_rejection(self) -> None:
        priv = self.tmp / "signing.key"
        pub = self.tmp / "signing.pub"
        res_gen = self.run_cli(["keygen", "--private-key-out", str(priv), "--public-key-out", str(pub)])
        self.assertEqual(res_gen.returncode, 0, res_gen.stderr)
        pub_b64 = res_gen.stdout.strip()
        secret_b64 = priv.read_text(encoding="utf-8").strip()

        pkg = self.make_dummy_zip(self.tmp / "MyApp-2.0.0.zip", payload_size=262_144)

        sig_env = self.run_cli(["sign", str(pkg)], env_extra={"DAZZLE_UPDATER_PRIVATE_KEY": secret_b64})
        self.assertEqual(sig_env.returncode, 0, sig_env.stderr)
        signature = sig_env.stdout.strip()
        self.assertEqual(len(base64.b64decode(signature)), 64)

        sig_file = self.tmp / "MyApp.sig"
        sig_from_keyfile = self.run_cli(["sign", str(pkg), "--key-file", str(priv), "--out", str(sig_file)])
        self.assertEqual(sig_from_keyfile.returncode, 0, sig_from_keyfile.stderr)
        self.assertEqual(sig_from_keyfile.stdout.strip(), signature)

        sig_from_stdin = self.run_cli(["sign", str(pkg), "--key-stdin"], stdin_text=secret_b64)
        self.assertEqual(sig_from_stdin.returncode, 0, sig_from_stdin.stderr)
        self.assertEqual(sig_from_stdin.stdout.strip(), signature)

        # Verify succeeds with inline values and with files.
        v1 = self.run_cli(["verify", str(pkg), "--public-key", pub_b64, "--signature", signature])
        self.assertEqual(v1.returncode, 0, v1.stderr)
        v2 = self.run_cli(["verify", str(pkg), "--public-key-file", str(pub), "--signature-file", str(sig_file)])
        self.assertEqual(v2.returncode, 0, v2.stderr)

        # Tamper 1 byte -> verify fails.
        data = bytearray(pkg.read_bytes())
        data[len(data) // 2] ^= 0x01
        tampered = self.make_dummy_file(self.tmp / "tampered.zip", bytes(data))
        v_tamper = self.run_cli(["verify", str(tampered), "--public-key", pub_b64, "--signature", signature])
        self.assertNotEqual(v_tamper.returncode, 0)

        # Wrong public key -> verify fails.
        priv2 = self.tmp / "other.key"
        pub2 = self.run_cli(["keygen", "--private-key-out", str(priv2)]).stdout.strip()
        v_wrong_key = self.run_cli(["verify", str(pkg), "--public-key", pub2, "--signature", signature])
        self.assertNotEqual(v_wrong_key.returncode, 0)

        # All-zero signature -> verify fails.
        zero_sig = base64.b64encode(b"\x00" * 64).decode("ascii")
        v_zero = self.run_cli(["verify", str(pkg), "--public-key", pub_b64, "--signature", zero_sig])
        self.assertNotEqual(v_zero.returncode, 0)

    def test_no_private_key_leak_in_stdout_or_stderr(self) -> None:
        priv = self.tmp / "secret.key"
        r_gen = self.run_cli(["keygen", "--private-key-out", str(priv)])
        self.assertEqual(r_gen.returncode, 0, r_gen.stderr)
        secret_b64 = priv.read_text(encoding="utf-8").strip()
        secret_prefix = secret_b64[:20]

        pkg = self.make_dummy_file(self.tmp / "pkg.zip", b"hello-dazzle-updater")

        for cmd_args, stdin_text in [
            (["pubkey", "--key-file", str(priv)], None),
            (["pubkey", "--key-stdin"], secret_b64),
            (["sign", str(pkg), "--json"], None),
            (
                [
                    "index",
                    "add",
                    "--out",
                    str(self.tmp / "frag.json"),
                    "--version",
                    "2.0.0",
                    "--platform",
                    "macos",
                    "--arch",
                    "universal",
                    "--format",
                    "zip",
                    "--url",
                    "https://cdn.example.com/pkg.zip",
                    "--file",
                    str(pkg),
                    "--sign",
                ],
                None,
            ),
        ]:
            res = self.run_cli(
                cmd_args,
                env_extra={"DAZZLE_UPDATER_PRIVATE_KEY": secret_b64},
                stdin_text=stdin_text,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertNotIn(secret_b64, res.stdout)
            self.assertNotIn(secret_b64, res.stderr)
            self.assertNotIn(secret_prefix, res.stdout)
            self.assertNotIn(secret_prefix, res.stderr)

        # Invalid secret sentinel must NEVER be echoed in any error path.
        sentinel = "TOP_SECRET_SENTINEL_DO_NOT_LOG_987654321"
        bad_file = self.tmp / "bad.key"
        bad_file.write_text(sentinel + "\n", encoding="utf-8")

        for args, env_extra, stdin_text in [
            (["pubkey"], {"DAZZLE_UPDATER_PRIVATE_KEY": sentinel}, None),
            (["pubkey", "--key-stdin"], None, sentinel),
            (["pubkey", "--key-file", str(bad_file)], None, None),
            (["sign", str(pkg), f"--private-key={sentinel}"], None, None),
            (["sign", str(pkg), "--key", sentinel], None, None),
        ]:
            res = self.run_cli(args, env_extra=env_extra, stdin_text=stdin_text)
            self.assertNotEqual(res.returncode, 0)
            self.assertNotIn(sentinel, res.stdout)
            self.assertNotIn(sentinel, res.stderr)

    def test_parallel_three_platform_merge_and_preflight(self) -> None:
        priv = self.tmp / "signing.key"
        pub = self.tmp / "signing.pub"
        self.assertEqual(
            self.run_cli(["keygen", "--private-key-out", str(priv), "--public-key-out", str(pub)]).returncode,
            0,
        )
        secret_b64 = priv.read_text(encoding="utf-8").strip()
        env = {"DAZZLE_UPDATER_PRIVATE_KEY": secret_b64}

        dist = self.tmp / "dist"
        mac_pkg = self.make_dummy_zip(dist / "releases" / "2.0.0" / "App-2.0.0-macos.zip", 8192)
        win_pkg = self.make_dummy_file(dist / "releases" / "2.0.0" / "App-2.0.0-win-x64.exe", b"MZ" + b"W" * 4096)
        lin_pkg = self.make_dummy_zip(dist / "releases" / "2.0.0" / "App-2.0.0-linux-x64.zip", 8192)

        # Existing historical 1.0.0 release index.
        existing = self.tmp / "existing.json"
        self.assertEqual(self.run_cli(["index", "init", "--out", str(existing), "--channel", "stable"]).returncode, 0)
        old_pkg = self.make_dummy_file(self.tmp / "old.zip", b"old-release-bytes")
        r_old = self.run_cli(
            [
                "index",
                "add",
                "--index",
                str(existing),
                "--version",
                "1.0.0",
                "--platform",
                "macos",
                "--arch",
                "universal",
                "--format",
                "zip",
                "--url",
                "https://cdn.example.com/releases/1.0.0/App-1.0.0-macos.zip",
                "--file",
                str(old_pkg),
                "--sign",
            ],
            env_extra=env,
        )
        self.assertEqual(r_old.returncode, 0, r_old.stderr)

        # Parallel platform CI fragments for 2.0.0.
        notes_file = self.tmp / "notes.md"
        notes_file.write_text("## 2.0.0\n\n- Faster updates\n", encoding="utf-8")

        mac_frag = self.tmp / "mac.json"
        win_frag = self.tmp / "win.json"
        lin_frag = self.tmp / "lin.json"

        self.assertEqual(
            self.run_cli(
                [
                    "index",
                    "add",
                    "--out",
                    str(mac_frag),
                    "--version",
                    "2.0.0",
                    "--display-version",
                    "2.0",
                    "--channel",
                    "stable",
                    "--date",
                    "2026-10-01T00:00:00Z",
                    "--release-notes-file",
                    str(notes_file),
                    "--platform",
                    "macos",
                    "--arch",
                    "universal",
                    "--format",
                    "zip",
                    "--min-os",
                    "12.0",
                    "--url",
                    "https://cdn.example.com/releases/2.0.0/App-2.0.0-macos.zip",
                    "--file",
                    str(mac_pkg),
                    "--sign",
                ],
                env_extra=env,
            ).returncode,
            0,
        )
        self.assertEqual(
            self.run_cli(
                [
                    "index",
                    "add",
                    "--out",
                    str(win_frag),
                    "--version",
                    "2.0.0",
                    "--channel",
                    "stable",
                    "--platform",
                    "windows",
                    "--arch",
                    "x64",
                    "--format",
                    "exe",
                    "--installer-arguments",
                    "/SILENT",
                    "--min-os",
                    "10.0.17763",
                    "--url",
                    "https://cdn.example.com/releases/2.0.0/App-2.0.0-win-x64.exe",
                    "--file",
                    str(win_pkg),
                    "--sign",
                ],
                env_extra=env,
            ).returncode,
            0,
        )
        self.assertEqual(
            self.run_cli(
                [
                    "index",
                    "add",
                    "--out",
                    str(lin_frag),
                    "--version",
                    "2.0.0",
                    "--channel",
                    "stable",
                    "--platform",
                    "linux",
                    "--arch",
                    "x64",
                    "--format",
                    "zip",
                    "--url",
                    "https://cdn.example.com/releases/2.0.0/App-2.0.0-linux-x64.zip",
                    "--file",
                    str(lin_pkg),
                    "--sign",
                ],
                env_extra=env,
            ).returncode,
            0,
        )

        merged = self.tmp / "releases.json"
        r_merge = self.run_cli(
            [
                "index",
                "merge",
                "--out",
                str(merged),
                str(existing),
                str(mac_frag),
                str(win_frag),
                str(lin_frag),
            ]
        )
        self.assertEqual(r_merge.returncode, 0, r_merge.stderr)

        data = json.loads(merged.read_text(encoding="utf-8"))
        self.assertEqual(data["schema"], 1)
        self.assertEqual([r["version"] for r in data["releases"]], ["2.0.0", "1.0.0"])
        self.assertEqual(len(data["releases"][0]["assets"]), 3)

        # Full preflight with local asset verification scoped to 2.0.0 + real ParseReleaseIndex dry-run.
        r_pre = self.run_cli(
            [
                "preflight",
                str(merged),
                "--public-key-file",
                str(pub),
                "--assets-dir",
                str(dist),
                "--verify-version",
                "2.0.0",
                "--only-channel",
                "stable",
                "--require-https",
                "--current-version",
                "1.0.0",
                "--expect-desktop",
                "--expect-version",
                "2.0.0",
                "--json",
            ]
        )
        self.assertEqual(r_pre.returncode, 0, r_pre.stderr + r_pre.stdout)
        report = json.loads(r_pre.stdout)
        self.assertTrue(report["ok"])
        self.assertEqual(report["verifiedAssets"], 3)
        self.assertEqual(len(report["selections"]), 4)
        self.assertTrue(all(s["passed"] and s["selectedVersion"] == "2.0.0" for s in report["selections"]))

    def test_duplicate_target_rejection(self) -> None:
        priv = self.tmp / "signing.key"
        self.run_cli(["keygen", "--private-key-out", str(priv)])
        env = {"DAZZLE_UPDATER_PRIVATE_KEY": priv.read_text(encoding="utf-8").strip()}
        pkg = self.make_dummy_file(self.tmp / "a.zip", b"payload")

        idx = self.tmp / "idx.json"
        common = [
            "index",
            "add",
            "--index",
            str(idx),
            "--create",
            "--version",
            "2.0.0",
            "--platform",
            "macos",
            "--arch",
            "arm64",
            "--format",
            "zip",
            "--url",
            "https://cdn.example.com/a.zip",
            "--file",
            str(pkg),
            "--sign",
        ]
        self.assertEqual(self.run_cli(common, env_extra=env).returncode, 0)
        # Adding same platform/arch again fails.
        dup_add = self.run_cli(common, env_extra=env)
        self.assertNotEqual(dup_add.returncode, 0)
        self.assertIn("duplicate", dup_add.stderr.lower())

        # Merging two fragments with the same target fails.
        f1 = self.tmp / "f1.json"
        f2 = self.tmp / "f2.json"
        f1.write_text(idx.read_text(encoding="utf-8"), encoding="utf-8")
        f2.write_text(idx.read_text(encoding="utf-8"), encoding="utf-8")
        dup_merge = self.run_cli(["index", "merge", "--out", str(self.tmp / "m.json"), str(f1), str(f2)])
        self.assertNotEqual(dup_merge.returncode, 0)
        self.assertIn("duplicate", dup_merge.stderr.lower())

        # Hand-crafted index with implicit universal + explicit universal fails preflight.
        valid_sig = self.run_cli(["sign", str(pkg)], env_extra=env).stdout.strip()
        bad_dup = self.tmp / "dup-universal.json"
        bad_dup.write_text(
            json.dumps(
                {
                    "schema": 1,
                    "releases": [
                        {
                            "version": "2.0.0",
                            "assets": [
                                {
                                    "platform": "macos",
                                    "url": "https://cdn.example.com/u1.zip",
                                    "format": "zip",
                                    "signature": valid_sig,
                                },
                                {
                                    "platform": "macos",
                                    "arch": "universal",
                                    "url": "https://cdn.example.com/u2.zip",
                                    "format": "zip",
                                    "signature": valid_sig,
                                },
                            ],
                        }
                    ],
                }
            ),
            encoding="utf-8",
        )
        r_val = self.run_cli(["preflight", str(bad_dup), "--expect", "macos/arm64"])
        self.assertNotEqual(r_val.returncode, 0)
        self.assertIn("duplicate", r_val.stderr.lower())

    def test_bad_signature_rejection(self) -> None:
        priv = self.tmp / "signing.key"
        pub = self.tmp / "signing.pub"
        self.run_cli(["keygen", "--private-key-out", str(priv), "--public-key-out", str(pub)])
        env = {"DAZZLE_UPDATER_PRIVATE_KEY": priv.read_text(encoding="utf-8").strip()}

        pkg = self.make_dummy_file(self.tmp / "dist" / "app.zip", b"original-bytes")
        good_sig = self.run_cli(["sign", str(pkg)], env_extra=env).stdout.strip()

        def write_index(name: str, sig: str | None) -> Path:
            asset: dict[str, object] = {
                "platform": "macos",
                "arch": "arm64",
                "url": "https://cdn.example.com/app.zip",
                "format": "zip",
                "size": pkg.stat().st_size,
            }
            if sig is not None:
                asset["signature"] = sig
            p = self.tmp / name
            p.write_text(
                json.dumps({"schema": 1, "releases": [{"version": "2.0.0", "assets": [asset]}]}),
                encoding="utf-8",
            )
            return p

        # Missing signature, malformed base64, short signature, all-zero signature.
        for name, sig in [
            ("missing.json", None),
            ("malformed.json", "not!valid!base64"),
            ("short.json", base64.b64encode(b"short").decode("ascii")),
            ("zero.json", base64.b64encode(b"\x00" * 64).decode("ascii")),
        ]:
            idx = write_index(name, sig)
            res = self.run_cli(["index", "validate", str(idx)])
            self.assertNotEqual(res.returncode, 0, f"expected {name} to fail")

        # Syntactically valid signature that fails cryptographic check against tampered file.
        idx_good = write_index("good.json", good_sig)
        self.assertEqual(
            self.run_cli(
                [
                    "preflight",
                    str(idx_good),
                    "--public-key-file",
                    str(pub),
                    "--assets-dir",
                    str(self.tmp / "dist"),
                    "--expect",
                    "macos/arm64",
                ]
            ).returncode,
            0,
        )
        # Mutate one byte (same file size!) -> Ed25519 signature verification must fail.
        pkg.write_bytes(b"original-byteX")
        r_tamper = self.run_cli(
            [
                "preflight",
                str(idx_good),
                "--public-key-file",
                str(pub),
                "--assets-dir",
                str(self.tmp / "dist"),
                "--expect",
                "macos/arm64",
            ]
        )
        self.assertNotEqual(r_tamper.returncode, 0)
        self.assertIn("signature verification failed", r_tamper.stderr.lower())

    def test_beta_in_stable_and_channel_isolation(self) -> None:
        priv = self.tmp / "signing.key"
        self.run_cli(["keygen", "--private-key-out", str(priv)])
        env = {"DAZZLE_UPDATER_PRIVATE_KEY": priv.read_text(encoding="utf-8").strip()}
        pkg = self.make_dummy_file(self.tmp / "pkg.zip", b"beta-payload")
        sig = self.run_cli(["sign", str(pkg)], env_extra=env).stdout.strip()

        # `index add` rejects prerelease version in stable channel.
        r_add_beta_stable = self.run_cli(
            [
                "index",
                "add",
                "--out",
                str(self.tmp / "bad.json"),
                "--version",
                "2.0.0-beta.1",
                "--channel",
                "stable",
                "--platform",
                "macos",
                "--format",
                "zip",
                "--url",
                "https://cdn.example.com/pkg.zip",
                "--signature",
                sig,
            ]
        )
        self.assertNotEqual(r_add_beta_stable.returncode, 0)

        # Preflight rejects prerelease leaking into stable (both explicit and default omitted channel).
        for ch_field in [{"channel": "stable"}, {}]:
            bad_doc = self.tmp / f"leak-{len(ch_field)}.json"
            rel = {
                "version": "2.0.0-beta.1",
                **ch_field,
                "assets": [
                    {
                        "platform": "macos",
                        "arch": "universal",
                        "format": "zip",
                        "url": "https://cdn.example.com/pkg.zip",
                        "signature": sig,
                    }
                ],
            }
            bad_doc.write_text(json.dumps({"schema": 1, "releases": [rel]}), encoding="utf-8")
            r_pre = self.run_cli(["preflight", str(bad_doc), "--expect", "macos/arm64"])
            self.assertNotEqual(r_pre.returncode, 0)
            self.assertIn("prerelease", r_pre.stderr.lower())

        # Beta version in beta channel is accepted, and rejected if --only-channel stable is enforced.
        multi = self.tmp / "multi.json"
        multi.write_text(
            json.dumps(
                {
                    "schema": 1,
                    "releases": [
                        {
                            "version": "1.9.0",
                            "channel": "stable",
                            "assets": [
                                {
                                    "platform": "macos",
                                    "arch": "universal",
                                    "format": "zip",
                                    "url": "https://cdn.example.com/1.9.0.zip",
                                    "signature": sig,
                                }
                            ],
                        },
                        {
                            "version": "2.0.0-beta.1",
                            "channel": "beta",
                            "assets": [
                                {
                                    "platform": "macos",
                                    "arch": "universal",
                                    "format": "zip",
                                    "url": "https://cdn.example.com/2.0.0-beta.1.zip",
                                    "signature": sig,
                                }
                            ],
                        },
                    ],
                }
            ),
            encoding="utf-8",
        )
        # Strict single-channel stable feed rejects beta entry.
        r_only_stable = self.run_cli(["preflight", str(multi), "--only-channel", "stable", "--expect", "macos/arm64"])
        self.assertNotEqual(r_only_stable.returncode, 0)

        # Multi-channel dry-run confirms stable selects 1.9.0 and beta selects 2.0.0-beta.1.
        r_multi = self.run_cli(
            [
                "preflight",
                str(multi),
                "--expect",
                "macos/arm64:stable",
                "--expect",
                "macos/arm64:beta",
                "--json",
            ]
        )
        self.assertEqual(r_multi.returncode, 0, r_multi.stderr)
        parsed = json.loads(r_multi.stdout)
        by_channel = {s["channel"]: s["selectedVersion"] for s in parsed["selections"]}
        self.assertEqual(by_channel, {"stable": "1.9.0", "beta": "2.0.0-beta.1"})

    def test_missing_expected_platform_unsupported_format_and_min_os(self) -> None:
        priv = self.tmp / "signing.key"
        self.run_cli(["keygen", "--private-key-out", str(priv)])
        env = {"DAZZLE_UPDATER_PRIVATE_KEY": priv.read_text(encoding="utf-8").strip()}
        pkg = self.make_dummy_file(self.tmp / "pkg.zip", b"bytes")
        sig = self.run_cli(["sign", str(pkg)], env_extra=env).stdout.strip()

        # Missing linux asset -> fails preflight expecting linux/x64.
        no_linux = self.tmp / "no-linux.json"
        no_linux.write_text(
            json.dumps(
                {
                    "schema": 1,
                    "releases": [
                        {
                            "version": "2.0.0",
                            "assets": [
                                {
                                    "platform": "macos",
                                    "arch": "universal",
                                    "format": "zip",
                                    "minimumSystemVersion": "14.0",
                                    "url": "https://cdn.example.com/mac.zip",
                                    "signature": sig,
                                },
                                {
                                    "platform": "windows",
                                    "arch": "x64",
                                    "format": "exe",
                                    "url": "https://cdn.example.com/win.exe",
                                    "signature": sig,
                                },
                            ],
                        }
                    ],
                }
            ),
            encoding="utf-8",
        )
        r_missing = self.run_cli(
            ["preflight", str(no_linux), "--expect", "macos/arm64,windows/x64,linux/x64"]
        )
        self.assertNotEqual(r_missing.returncode, 0)
        self.assertIn("linux/x64", r_missing.stderr)

        # minimumSystemVersion gate tested via real ParseReleaseIndex selector.
        r_old_os = self.run_cli(["preflight", str(no_linux), "--expect", "macos/arm64@13.0"])
        self.assertNotEqual(r_old_os.returncode, 0)
        r_new_os = self.run_cli(["preflight", str(no_linux), "--expect", "macos/arm64@14.0"])
        self.assertEqual(r_new_os.returncode, 0, r_new_os.stderr)

        # Unsupported format (dmg on macOS) rejected both by schema check and real selector.
        dmg_idx = self.tmp / "dmg.json"
        dmg_idx.write_text(
            json.dumps(
                {
                    "schema": 1,
                    "releases": [
                        {
                            "version": "2.0.0",
                            "assets": [
                                {
                                    "platform": "macos",
                                    "arch": "universal",
                                    "format": "dmg",
                                    "url": "https://cdn.example.com/mac.dmg",
                                    "signature": sig,
                                }
                            ],
                        }
                    ],
                }
            ),
            encoding="utf-8",
        )
        r_dmg = self.run_cli(["preflight", str(dmg_idx), "--expect", "macos/arm64", "--json"])
        self.assertNotEqual(r_dmg.returncode, 0)
        dmg_report = json.loads(r_dmg.stdout)
        self.assertEqual(dmg_report["selections"][0]["errorCode"], "unsupported-format")

    def test_e2e_cli_signed_index_served_over_http_with_updater_example(self) -> None:
        if not UPDATER_EXAMPLE_PATH or not os.path.isfile(UPDATER_EXAMPLE_PATH):
            self.skipTest("updater_example binary not provided")

        plat, arch, fmt = host_platform_and_format()
        if plat not in ("macos", "linux", "windows"):
            self.skipTest(f"unsupported host platform {plat}")

        priv = self.tmp / "release.key"
        pub = self.tmp / "release.pub"
        r_gen = self.run_cli(["keygen", "--private-key-out", str(priv), "--public-key-out", str(pub)])
        self.assertEqual(r_gen.returncode, 0, r_gen.stderr)
        pub_b64 = pub.read_text(encoding="utf-8").strip()
        env = {"DAZZLE_UPDATER_PRIVATE_KEY": priv.read_text(encoding="utf-8").strip()}

        web_root = self.tmp / "www"
        pkg_rel = f"packages/MyApp-2.0.0-{plat}-{arch}.{fmt}"
        pkg_path = web_root / pkg_rel
        if fmt == "zip":
            self.make_dummy_zip(pkg_path, payload_size=32_768)
        else:
            self.make_dummy_file(pkg_path, b"MZ" + b"D" * 32_768)

        # Start a local static HTTP server serving web_root.
        handler = functools.partial(QuietHandler, directory=str(web_root))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            base_url = f"http://127.0.0.1:{port}"
            frag = self.tmp / "host-frag.json"
            r_add = self.run_cli(
                [
                    "index",
                    "add",
                    "--out",
                    str(frag),
                    "--version",
                    "2.0.0",
                    "--display-version",
                    "2.0",
                    "--channel",
                    "stable",
                    "--release-notes",
                    "## 2.0.0\n\nSigned by dazzle-updater CLI.",
                    "--platform",
                    plat,
                    "--arch",
                    arch,
                    "--format",
                    fmt,
                    "--url",
                    f"{base_url}/{pkg_rel}",
                    "--file",
                    str(pkg_path),
                    "--sign",
                ],
                env_extra=env,
            )
            self.assertEqual(r_add.returncode, 0, r_add.stderr)

            # Publish releases.json AFTER immutable asset is already in place, and run preflight first.
            staged_index = self.tmp / "releases.staged.json"
            r_merge = self.run_cli(["index", "merge", "--out", str(staged_index), str(frag)])
            self.assertEqual(r_merge.returncode, 0, r_merge.stderr)

            r_pre = self.run_cli(
                [
                    "preflight",
                    str(staged_index),
                    "--public-key-file",
                    str(pub),
                    "--assets-dir",
                    str(web_root),
                    "--only-channel",
                    "stable",
                    "--current-version",
                    "1.0.0",
                    "--expect",
                    f"{plat}/{arch}",
                    "--expect-version",
                    "2.0.0",
                ]
            )
            self.assertEqual(r_pre.returncode, 0, r_pre.stderr + r_pre.stdout)

            # Atomically publish releases.json to web_root.
            published_index = web_root / "releases.json"
            published_index.write_text(staged_index.read_text(encoding="utf-8"), encoding="utf-8")

            # Run real updater_example client: check, download, and Ed25519 verify!
            client_ok = subprocess.run(
                [UPDATER_EXAMPLE_PATH, f"{base_url}/releases.json", pub_b64, "1.0.0"],
                text=True,
                capture_output=True,
                timeout=30,
            )
            self.assertEqual(
                client_ok.returncode,
                0,
                f"updater_example failed:\nstdout:\n{client_ok.stdout}\nstderr:\n{client_ok.stderr}",
            )
            self.assertIn("2.0.0", client_ok.stdout)
            self.assertIn("downloaded and signature verified", client_ok.stdout)

            # Tamper 1 byte in the served package -> updater_example must fail with signature error.
            raw = bytearray(pkg_path.read_bytes())
            raw[len(raw) // 2] ^= 0xFF
            pkg_path.write_bytes(bytes(raw))
            client_tampered = subprocess.run(
                [UPDATER_EXAMPLE_PATH, f"{base_url}/releases.json", pub_b64, "1.0.0"],
                text=True,
                capture_output=True,
                timeout=30,
            )
            self.assertNotEqual(client_tampered.returncode, 0)
            self.assertIn("signature", client_tampered.stderr.lower())
        finally:
            server.shutdown()
            server.server_close()
            thread.join(timeout=5)


def main() -> int:
    global CLI_PATH, UPDATER_EXAMPLE_PATH
    if len(sys.argv) < 2:
        print("usage: cli_test.py <dazzle-updater-cli> [updater_example]", file=sys.stderr)
        return 2
    CLI_PATH = sys.argv[1]
    UPDATER_EXAMPLE_PATH = sys.argv[2] if len(sys.argv) >= 3 else ""
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(DazzleUpdaterCliTests)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    raise SystemExit(main())
