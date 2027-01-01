#!/usr/bin/env python3
"""End-to-end Windows EXE and MSI installation test for dazzle_updater.

Builds repeatable, self-contained EXE and WiX MSI test installers around the real
`updater_example` binary (compiled with v1.0.0 and v2.0.0 Win32 VERSIONINFO resources),
signs every package with `fixture_signer` (Ed25519), serves them from a local HTTP
release-index server, and verifies:

  EXE suite:
    1. Wrong Ed25519 public key rejected (`signature`), v1.0.0 untouched
    2. Tampered EXE package rejected (`signature`), v1.0.0 untouched
    3. User cancel (`/MODE=cancel` -> exit 1223 ERROR_CANCELLED), v1.0.0 untouched
    4. Permission denied (ACL deny-write on install dir -> exit 5 ERROR_ACCESS_DENIED),
       v1.0.0 untouched
    5. Installer failure (`/MODE=fail` -> exit 1603 ERROR_INSTALL_FAILURE), v1.0.0 untouched
    6. Retry upgrade v1.0.0 -> v2.0.0, silent replacement, relaunch probe, and next-launch
       version check (`current version: 2.0.0`, `up to date`, VERSIONINFO == 2.0.0)

  MSI suite (real WiX per-user MSI + msiexec /i MajorUpgrade):
    1. Baseline v1.0.0 MSI install reports `current version: 1.0.0`
    2. Wrong Ed25519 public key rejected (`signature`), v1.0.0 untouched
    3. User cancel (`SIMULATE_CANCEL=1`), v1.0.0 untouched
    4. Installer failure (`FAIL_INSTALL=1` -> msiexec 1603), v1.0.0 untouched
    5. Permission denied (ACL deny-write on install dir -> msiexec fails & rolls back),
       v1.0.0 untouched
    6. Retry upgrade v1.0.0 -> v2.0.0 via `msiexec /i` MajorUpgrade, CustomAction relaunch
       probe, and next-launch version check (`current version: 2.0.0`, `up to date`,
       VERSIONINFO == 2.0.0)

All install directories, download caches (`LOCALAPPDATA`), temp files, registry keys,
and MSI product registrations are isolated per run and cleaned up on exit.
"""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import functools
import http.server
import json
import os
from pathlib import Path
import platform
import re
import shutil
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
import uuid


RT_RCDATA = 10
RES_PAYLOAD_APP = 101
RES_PAYLOAD_MARKER = 102

ERROR_ACCESS_DENIED = 5
ERROR_CANCELLED = 1223
ERROR_INSTALL_FAILURE = 1603


class E2EFailure(RuntimeError):
  pass


def detect_arch() -> str:
  machine = platform.machine().lower()
  if machine in ("amd64", "x86_64"):
    return "x64"
  if machine in ("arm64", "aarch64"):
    return "arm64"
  if machine in ("x86", "i386", "i686"):
    return "x86"
  return "x64"


def read_text_best_effort(path: Path) -> str:
  if not path.exists():
    return ""
  raw = path.read_bytes()
  if not raw:
    return ""
  if raw.startswith(b"\xff\xfe") or raw.startswith(b"\xfe\xff"):
    return raw.decode("utf-16", errors="replace")
  # Windows Installer /L*v logs are often UTF-16LE without BOM or with NUL every other byte.
  if b"\x00" in raw[:512]:
    return raw.decode("utf-16-le", errors="replace")
  try:
    return raw.decode("utf-8")
  except UnicodeDecodeError:
    return raw.decode("mbcs", errors="replace")


def read_file_product_version(exe_path: Path) -> str:
  """Read StringFileInfo\\*\\ProductVersion via Win32 version.dll."""
  version_dll = ctypes.WinDLL("version", use_last_error=True)

  GetFileVersionInfoSizeW = version_dll.GetFileVersionInfoSizeW
  GetFileVersionInfoSizeW.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(wintypes.DWORD)]
  GetFileVersionInfoSizeW.restype = wintypes.DWORD

  GetFileVersionInfoW = version_dll.GetFileVersionInfoW
  GetFileVersionInfoW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p]
  GetFileVersionInfoW.restype = wintypes.BOOL

  VerQueryValueW = version_dll.VerQueryValueW
  VerQueryValueW.argtypes = [
      ctypes.c_void_p,
      wintypes.LPCWSTR,
      ctypes.POINTER(ctypes.c_void_p),
      ctypes.POINTER(wintypes.UINT),
  ]
  VerQueryValueW.restype = wintypes.BOOL

  handle = wintypes.DWORD(0)
  size = GetFileVersionInfoSizeW(str(exe_path), ctypes.byref(handle))
  if size == 0:
    raise E2EFailure(
        f"GetFileVersionInfoSizeW failed for {exe_path} (error {ctypes.get_last_error()})"
    )

  buf = ctypes.create_string_buffer(size)
  if not GetFileVersionInfoW(str(exe_path), 0, size, buf):
    raise E2EFailure(
        f"GetFileVersionInfoW failed for {exe_path} (error {ctypes.get_last_error()})"
    )

  trans_ptr = ctypes.c_void_p()
  trans_len = wintypes.UINT(0)
  if not VerQueryValueW(
      buf, "\\VarFileInfo\\Translation", ctypes.byref(trans_ptr), ctypes.byref(trans_len)
  ):
    raise E2EFailure(f"VerQueryValueW(Translation) failed for {exe_path}")
  if trans_len.value < 4:
    raise E2EFailure(f"Unexpected Translation size {trans_len.value} for {exe_path}")

  lang, codepage = (wintypes.WORD * 2).from_address(trans_ptr.value)
  subblock = f"\\StringFileInfo\\{lang:04x}{codepage:04x}\\ProductVersion"
  val_ptr = ctypes.c_void_p()
  val_len = wintypes.UINT(0)
  if not VerQueryValueW(buf, subblock, ctypes.byref(val_ptr), ctypes.byref(val_len)):
    raise E2EFailure(f"VerQueryValueW({subblock}) failed for {exe_path}")
  return ctypes.wstring_at(val_ptr.value).strip()


def embed_rcdata_resources(exe_path: Path, resources: dict[int, bytes]) -> None:
  """Embed binary payloads as RT_RCDATA resources inside a PE executable."""
  kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

  BeginUpdateResourceW = kernel32.BeginUpdateResourceW
  BeginUpdateResourceW.argtypes = [wintypes.LPCWSTR, wintypes.BOOL]
  BeginUpdateResourceW.restype = wintypes.HANDLE

  UpdateResourceW = kernel32.UpdateResourceW
  UpdateResourceW.argtypes = [
      wintypes.HANDLE,
      ctypes.c_void_p,
      ctypes.c_void_p,
      wintypes.WORD,
      ctypes.c_void_p,
      wintypes.DWORD,
  ]
  UpdateResourceW.restype = wintypes.BOOL

  EndUpdateResourceW = kernel32.EndUpdateResourceW
  EndUpdateResourceW.argtypes = [wintypes.HANDLE, wintypes.BOOL]
  EndUpdateResourceW.restype = wintypes.BOOL

  handle = BeginUpdateResourceW(str(exe_path), False)
  if not handle:
    raise E2EFailure(
        f"BeginUpdateResourceW failed for {exe_path} (error {ctypes.get_last_error()})"
    )

  ok = False
  try:
    for res_id, payload in resources.items():
      buf = ctypes.create_string_buffer(payload, len(payload))
      if not UpdateResourceW(
          handle,
          ctypes.c_void_p(RT_RCDATA),
          ctypes.c_void_p(res_id),
          0,
          buf,
          len(payload),
      ):
        raise E2EFailure(
            f"UpdateResourceW(id={res_id}) failed for {exe_path} "
            f"(error {ctypes.get_last_error()})"
        )
    ok = True
  finally:
    if not EndUpdateResourceW(handle, not ok):
      err = ctypes.get_last_error()
      if ok:
        raise E2EFailure(f"EndUpdateResourceW failed for {exe_path} (error {err})")


def find_wix_executable() -> str:
  wix = shutil.which("wix")
  if wix:
    return wix
  candidate = Path.home() / ".dotnet" / "tools" / "wix.exe"
  if candidate.is_file():
    return str(candidate)
  raise E2EFailure(
      "WiX CLI (`wix.exe`) was not found on PATH or in %USERPROFILE%\\.dotnet\\tools. "
      "Install WiX v4/v5 (`dotnet tool install --global wix`) to run the MSI E2E test."
  )


def run_checked(cmd: list[str], *, cwd: Path | None = None, env: dict[str, str] | None = None,
                timeout: int = 120) -> subprocess.CompletedProcess[str]:
  proc = subprocess.run(
      cmd,
      cwd=str(cwd) if cwd else None,
      env=env,
      capture_output=True,
      text=True,
      encoding="utf-8",
      errors="replace",
      timeout=timeout,
  )
  return proc


def deny_directory_write(directory: Path) -> None:
  """Deny creating/replacing/deleting files in `directory` while keeping execute allowed.

  Uses specific directory rights (WD,AD,DC) rather than generic `W`, because `icacls /deny (W)`
  also denies SYNCHRONIZE and prevents launching the existing v1.0.0 binary from that folder.
  """
  proc = run_checked(["icacls", str(directory), "/deny", "*S-1-1-0:(WD,AD,DC)"])
  if proc.returncode != 0:
    raise E2EFailure(f"icacls /deny failed on {directory}: {proc.stdout}\n{proc.stderr}")


def restore_directory_acl(directory: Path) -> None:
  if not directory.exists():
    return
  subprocess.run(
      ["icacls", str(directory), "/remove:d", "*S-1-1-0", "/T", "/C", "/Q"],
      capture_output=True,
      text=True,
      errors="replace",
  )
  subprocess.run(
      ["icacls", str(directory), "/reset", "/T", "/C", "/Q"],
      capture_output=True,
      text=True,
      errors="replace",
  )


class FeedServer:
  """Local HTTP server serving dynamic release indexes, signed packages, and relaunch probes."""

  def __init__(self, packages_dir: Path, log_path: Path):
    self.packages_dir = packages_dir
    self.log_path = log_path
    self._lock = threading.Lock()
    self._feeds: dict[str, bytes] = {}
    self._hits: dict[str, int] = {}
    self._server: socketserver.TCPServer | None = None
    self._thread: threading.Thread | None = None
    self.port: int = 0

  def set_feed(self, path: str, payload: dict) -> str:
    body = json.dumps(payload, indent=2).encode("utf-8")
    with self._lock:
      self._feeds[path] = body
    return f"http://127.0.0.1:{self.port}{path}"

  def hit_count(self, path: str) -> int:
    with self._lock:
      return self._hits.get(path, 0)

  def wait_for_hit(self, path: str, expected_min: int = 1, timeout: float = 30.0) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
      if self.hit_count(path) >= expected_min:
        return True
      time.sleep(0.1)
    return False

  def _record(self, line: str) -> None:
    with self._lock:
      with self.log_path.open("a", encoding="utf-8") as fh:
        fh.write(f"{time.strftime('%H:%M:%S')} {line}\n")

  def start(self) -> None:
    server_ref = self

    class Handler(http.server.BaseHTTPRequestHandler):
      protocol_version = "HTTP/1.0"

      def handle_one_request(self) -> None:
        try:
          super().handle_one_request()
        except (ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
          self.close_connection = True

      def log_message(self, fmt: str, *args) -> None:
        server_ref._record(f"{self.address_string()} {fmt % args}")

      def do_GET(self) -> None:
        path = self.path.split("?", 1)[0]
        with server_ref._lock:
          server_ref._hits[path] = server_ref._hits.get(path, 0) + 1
          feed_body = server_ref._feeds.get(path)

        if feed_body is not None:
          self.send_response(200)
          self.send_header("Content-Type", "application/json; charset=utf-8")
          self.send_header("Content-Length", str(len(feed_body)))
          self.send_header("Cache-Control", "no-store")
          self.end_headers()
          self.wfile.write(feed_body)
          return

        if path.startswith("/packages/"):
          rel = path[len("/packages/") :]
          if "/" in rel or "\\" in rel or ".." in rel:
            self.send_error(403, "Forbidden")
            return
          pkg = server_ref.packages_dir / rel
          if not pkg.is_file():
            self.send_error(404, "Package Not Found")
            return
          data = pkg.read_bytes()
          etag = f'"{pkg.stat().st_size}-{int(pkg.stat().st_mtime_ns)}"'
          self.send_response(200)
          self.send_header("Content-Type", "application/octet-stream")
          self.send_header("Content-Length", str(len(data)))
          self.send_header("Accept-Ranges", "bytes")
          self.send_header("ETag", etag)
          self.send_header("Cache-Control", "no-store")
          self.end_headers()
          self.wfile.write(data)
          return

        self.send_error(404, "Not Found")

    class ThreadingServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
      daemon_threads = True
      allow_reuse_address = True

    self._server = ThreadingServer(("127.0.0.1", 0), Handler)
    self.port = self._server.server_address[1]
    self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)
    self._thread.start()

  def stop(self) -> None:
    if self._server is not None:
      self._server.shutdown()
      self._server.server_close()
      self._server = None


class WindowsE2ERunner:
  def __init__(self, args: argparse.Namespace):
    self.app_v1 = Path(args.app_v1).resolve()
    self.app_v2 = Path(args.app_v2).resolve()
    self.exe_installer_template = Path(args.exe_installer).resolve()
    self.signer = Path(args.signer).resolve()
    self.wxs = Path(args.wxs).resolve()
    self.suite = args.suite
    self.keep_work_dir = args.keep_work_dir

    self.arch = detect_arch()
    self.run_id = uuid.uuid4().hex[:12]
    self.upgrade_code = str(uuid.uuid4()).upper()
    self.app_component_guid = str(uuid.uuid4()).upper()
    self.marker_component_guid = str(uuid.uuid4()).upper()
    self.work_dir = Path(tempfile.mkdtemp(prefix=f"dazzle-win-e2e-{self.run_id}-"))
    self.packages_dir = self.work_dir / "packages"
    self.logs_dir = self.work_dir / "logs"
    self.local_app_data = self.work_dir / "localappdata"
    self.temp_dir = self.work_dir / "temp"
    self.exe_install_dir = self.work_dir / "exe-app"
    self.msi_install_dir = self.work_dir / "msi-app"

    for d in (
        self.packages_dir,
        self.logs_dir,
        self.local_app_data,
        self.temp_dir,
        self.exe_install_dir,
        self.msi_install_dir,
    ):
      d.mkdir(parents=True, exist_ok=True)

    self.server = FeedServer(self.packages_dir, self.logs_dir / "http-server.log")
    self.acl_locked_dirs: list[Path] = []
    self.installed_msis: list[Path] = []
    self.step_logs: list[str] = []

    self.public_key = ""
    self.secret_key = ""
    self.other_public_key = ""

  def log(self, msg: str) -> None:
    line = f"[win-e2e] {msg}"
    print(line, flush=True)
    self.step_logs.append(line)

  def isolated_env(self) -> dict[str, str]:
    env = os.environ.copy()
    env["LOCALAPPDATA"] = str(self.local_app_data)
    env["TEMP"] = str(self.temp_dir)
    env["TMP"] = str(self.temp_dir)
    return env

  def gen_keys(self) -> None:
    proc = run_checked([str(self.signer), "gen-key"])
    if proc.returncode != 0:
      raise E2EFailure(f"fixture_signer gen-key failed: {proc.stderr}")
    for line in proc.stdout.splitlines():
      if line.startswith("public "):
        self.public_key = line[len("public ") :].strip()
      elif line.startswith("secret "):
        self.secret_key = line[len("secret ") :].strip()
    if not self.public_key or not self.secret_key:
      raise E2EFailure(f"fixture_signer gen-key produced incomplete output: {proc.stdout}")

    other = run_checked([str(self.signer), "gen-key"])
    if other.returncode != 0:
      raise E2EFailure(f"fixture_signer gen-key (other) failed: {other.stderr}")
    for line in other.stdout.splitlines():
      if line.startswith("public "):
        self.other_public_key = line[len("public ") :].strip()
    if not self.other_public_key or self.other_public_key == self.public_key:
      raise E2EFailure("failed to generate distinct wrong public key")

  def sign_file(self, path: Path) -> str:
    proc = run_checked([str(self.signer), "sign", self.secret_key, str(path)])
    if proc.returncode != 0 or not proc.stdout.strip():
      raise E2EFailure(f"fixture_signer sign failed for {path}: {proc.stderr}")
    return proc.stdout.strip()

  def build_release_index(
      self,
      *,
      package_name: str,
      pkg_format: str,
      signature: str,
      size: int,
      installer_arguments: str,
      version: str = "2.0.0",
  ) -> dict:
    return {
        "schema": 1,
        "releases": [
            {
                "version": version,
                "displayVersion": "2.0",
                "releaseNotes": f"## Windows {pkg_format.upper()} End-to-End Update",
                "assets": [
                    {
                        "platform": "windows",
                        "arch": self.arch,
                        "url": f"http://127.0.0.1:{self.server.port}/packages/{package_name}",
                        "size": size,
                        "format": pkg_format,
                        "signature": signature,
                        "installerArguments": installer_arguments,
                    }
                ],
            }
        ],
    }

  def run_app(
      self,
      app_exe: Path,
      feed_url: str,
      public_key: str,
      *,
      install: bool = False,
      label: str = "app",
  ) -> subprocess.CompletedProcess[str]:
    cmd = [str(app_exe), feed_url, public_key]
    if install:
      cmd.extend(["", "--install"])
    proc = run_checked(cmd, env=self.isolated_env(), timeout=60)
    log_file = self.logs_dir / f"{label}.log"
    log_file.write_text(
        f"CMD: {cmd}\nEXIT: {proc.returncode}\n--- STDOUT ---\n{proc.stdout}\n--- STDERR ---\n{proc.stderr}\n",
        encoding="utf-8",
    )
    return proc

  def wait_for_json_file(self, path: Path, timeout: float = 45.0) -> dict:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
      if path.is_file() and path.stat().st_size > 0:
        try:
          return json.loads(path.read_text(encoding="utf-8"))
        except json.JSONDecodeError:
          pass
      time.sleep(0.15)
    raise E2EFailure(f"timed out waiting for installer status file {path}")

  def wait_for_msi_completion(self, log_path: Path, timeout: float = 90.0) -> int:
    """Wait until msiexec finishes writing `MainEngineThread is returning <code>`."""
    pattern = re.compile(r"MainEngineThread is returning (\d+)")
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
      text = read_text_best_effort(log_path)
      match = pattern.search(text)
      if match:
        # Give Windows Installer a brief moment to close the log handle cleanly.
        time.sleep(0.3)
        return int(match.group(1))
      time.sleep(0.25)
    raise E2EFailure(f"timed out waiting for msiexec completion in {log_path}")

  def assert_app_version(self, app_exe: Path, expected_version: str, context: str) -> None:
    if not app_exe.is_file():
      raise E2EFailure(f"{context}: executable missing at {app_exe}")
    actual = read_file_product_version(app_exe)
    if actual != expected_version:
      raise E2EFailure(
          f"{context}: expected VERSIONINFO ProductVersion {expected_version}, got {actual}"
      )

  def build_exe_packages(self) -> tuple[Path, str, Path]:
    self.log("Building self-contained v2.0.0 EXE silent installer and tampered EXE fixture...")
    exe_setup = self.packages_dir / "DazzleUpdaterE2E-Setup-2.0.0.exe"
    shutil.copy2(self.exe_installer_template, exe_setup)
    embed_rcdata_resources(
        exe_setup,
        {
            RES_PAYLOAD_APP: self.app_v2.read_bytes(),
            RES_PAYLOAD_MARKER: b"shipped in 2.0.0 (exe)\n",
        },
    )
    exe_sig = self.sign_file(exe_setup)

    tampered_exe = self.packages_dir / "DazzleUpdaterE2E-Tampered-2.0.0.exe"
    data = bytearray(exe_setup.read_bytes())
    data[-1] ^= 0xFF
    tampered_exe.write_bytes(bytes(data))
    return exe_setup, exe_sig, tampered_exe

  def build_msi_package(self, wix_exe: str, version: str, app_binary: Path, marker_text: str) -> Path:
    marker = self.work_dir / f"marker-{version}.txt"
    marker.write_text(marker_text, encoding="utf-8")
    out_msi = self.packages_dir / f"DazzleUpdaterE2E-{version}.msi"
    cmd = [
        wix_exe,
        "build",
        str(self.wxs),
        "-arch",
        self.arch,
        "-d",
        f"ProductVersion={version}",
        "-d",
        f"UpgradeCode={self.upgrade_code}",
        "-d",
        f"AppComponentGuid={self.app_component_guid}",
        "-d",
        f"MarkerComponentGuid={self.marker_component_guid}",
        "-d",
        f"RunId={self.run_id}",
        "-d",
        f"AppExePath={app_binary}",
        "-d",
        f"MarkerPath={marker}",
        "-o",
        str(out_msi),
    ]
    proc = run_checked(cmd, timeout=120)
    (self.logs_dir / f"wix-build-{version}.log").write_text(
        f"CMD: {cmd}\nEXIT: {proc.returncode}\n{proc.stdout}\n{proc.stderr}\n", encoding="utf-8"
    )
    if proc.returncode != 0 or not out_msi.is_file():
      raise E2EFailure(f"wix build for {version} failed (exit {proc.returncode}): {proc.stdout}\n{proc.stderr}")
    return out_msi

  def run_exe_suite(self) -> None:
    self.log("=== Suite A: Windows EXE Installer E2E ===")
    exe_setup, exe_sig, tampered_exe = self.build_exe_packages()

    installed_exe = self.exe_install_dir / "DazzleUpdaterE2E.exe"
    shutil.copy2(self.app_v1, installed_exe)
    self.assert_app_version(installed_exe, "1.0.0", "exe initial setup")

    relaunch_feed = self.server.set_feed(
        "/relaunch-exe/releases.json",
        self.build_release_index(
            package_name=exe_setup.name,
            pkg_format="exe",
            signature=exe_sig,
            size=exe_setup.stat().st_size,
            installer_arguments="/SILENT",
        ),
    )

    # 1. Wrong signature rejected
    self.log("[EXE 1/6] Wrong Ed25519 signature rejected...")
    wrong_sig_feed = self.server.set_feed(
        "/exe/wrong-sig/releases.json",
        self.build_release_index(
            package_name=exe_setup.name,
            pkg_format="exe",
            signature=exe_sig,
            size=exe_setup.stat().st_size,
            installer_arguments=f'/SILENT /DIR="{self.exe_install_dir}"',
        ),
    )
    proc = self.run_app(
        installed_exe, wrong_sig_feed, self.other_public_key, install=True, label="exe_1_wrong_sig"
    )
    if proc.returncode == 0 or "signature" not in (proc.stdout + proc.stderr):
      raise E2EFailure(
          f"EXE wrong-signature did not fail with `signature`: exit={proc.returncode}\n"
          f"{proc.stdout}\n{proc.stderr}"
      )
    self.assert_app_version(installed_exe, "1.0.0", "after exe wrong-signature")

    # 2. Tampered EXE payload rejected before install (`signature`)
    self.log("[EXE 2/6] Tampered EXE package rejected with `signature`...")
    tampered_feed = self.server.set_feed(
        "/exe/tampered/releases.json",
        self.build_release_index(
            package_name=tampered_exe.name,
            pkg_format="exe",
            signature=exe_sig,
            size=tampered_exe.stat().st_size,
            installer_arguments=f'/SILENT /DIR="{self.exe_install_dir}"',
        ),
    )
    proc = self.run_app(
        installed_exe, tampered_feed, self.public_key, install=True, label="exe_2_tampered"
    )
    combined = proc.stdout + proc.stderr
    if proc.returncode == 0 or "download failed: signature:" not in combined:
      raise E2EFailure(f"EXE tampered package did not fail with `signature`:\n{combined}")
    self.assert_app_version(installed_exe, "1.0.0", "after exe tampered package")

    # 3. User cancel inside EXE installer (exit 1223 ERROR_CANCELLED)
    self.log("[EXE 3/6] User cancel inside EXE installer leaves v1.0.0 intact...")
    cancel_log = self.logs_dir / "exe_3_cancel_installer.log"
    cancel_status = self.logs_dir / "exe_3_cancel_status.json"
    cancel_feed = self.server.set_feed(
        "/exe/cancel/releases.json",
        self.build_release_index(
            package_name=exe_setup.name,
            pkg_format="exe",
            signature=exe_sig,
            size=exe_setup.stat().st_size,
            installer_arguments=(
                f'/SILENT /MODE=cancel /DIR="{self.exe_install_dir}" '
                f'/LOG="{cancel_log}" /STATUS="{cancel_status}"'
            ),
        ),
    )
    proc = self.run_app(
        installed_exe, cancel_feed, self.public_key, install=True, label="exe_3_cancel_app"
    )
    if proc.returncode != 0 or "installer started" not in proc.stdout:
      raise E2EFailure(f"EXE cancel handoff failed:\n{proc.stdout}\n{proc.stderr}")
    status = self.wait_for_json_file(cancel_status)
    if status.get("exitCode") != ERROR_CANCELLED:
      raise E2EFailure(f"EXE cancel expected exitCode {ERROR_CANCELLED}, got {status}")
    self.assert_app_version(installed_exe, "1.0.0", "after exe user cancel")

    # 4. Permission denied (ACL deny-write on install dir -> ERROR_ACCESS_DENIED)
    self.log("[EXE 4/6] Permission denied on install dir fails cleanly without corrupting v1.0.0...")
    perm_log = self.logs_dir / "exe_4_perm_installer.log"
    perm_status = self.logs_dir / "exe_4_perm_status.json"
    perm_feed = self.server.set_feed(
        "/exe/perm/releases.json",
        self.build_release_index(
            package_name=exe_setup.name,
            pkg_format="exe",
            signature=exe_sig,
            size=exe_setup.stat().st_size,
            installer_arguments=(
                f'/SILENT /MODE=install /DIR="{self.exe_install_dir}" '
                f'/LOG="{perm_log}" /STATUS="{perm_status}"'
            ),
        ),
    )
    deny_directory_write(self.exe_install_dir)
    self.acl_locked_dirs.append(self.exe_install_dir)
    try:
      proc = self.run_app(
          installed_exe, perm_feed, self.public_key, install=True, label="exe_4_perm_app"
      )
      if proc.returncode != 0 or "installer started" not in proc.stdout:
        raise E2EFailure(f"EXE permission-denied handoff failed:\n{proc.stdout}\n{proc.stderr}")
      status = self.wait_for_json_file(perm_status)
      if status.get("win32Error") != ERROR_ACCESS_DENIED:
        raise E2EFailure(
            f"EXE permission-denied expected win32Error {ERROR_ACCESS_DENIED}, got {status}"
        )
    finally:
      restore_directory_acl(self.exe_install_dir)
      if self.exe_install_dir in self.acl_locked_dirs:
        self.acl_locked_dirs.remove(self.exe_install_dir)
    self.assert_app_version(installed_exe, "1.0.0", "after exe permission denied")

    # 5. Installer failure (/MODE=fail -> exit 1603 ERROR_INSTALL_FAILURE)
    self.log("[EXE 5/6] Simulated EXE installer failure (1603) leaves v1.0.0 intact...")
    fail_log = self.logs_dir / "exe_5_fail_installer.log"
    fail_status = self.logs_dir / "exe_5_fail_status.json"
    fail_feed = self.server.set_feed(
        "/exe/fail/releases.json",
        self.build_release_index(
            package_name=exe_setup.name,
            pkg_format="exe",
            signature=exe_sig,
            size=exe_setup.stat().st_size,
            installer_arguments=(
                f'/SILENT /MODE=fail /DIR="{self.exe_install_dir}" '
                f'/LOG="{fail_log}" /STATUS="{fail_status}"'
            ),
        ),
    )
    proc = self.run_app(
        installed_exe, fail_feed, self.public_key, install=True, label="exe_5_fail_app"
    )
    if proc.returncode != 0 or "installer started" not in proc.stdout:
      raise E2EFailure(f"EXE installer-failure handoff failed:\n{proc.stdout}\n{proc.stderr}")
    status = self.wait_for_json_file(fail_status)
    if status.get("exitCode") != ERROR_INSTALL_FAILURE:
      raise E2EFailure(f"EXE installer-failure expected exitCode {ERROR_INSTALL_FAILURE}, got {status}")
    self.assert_app_version(installed_exe, "1.0.0", "after exe installer failure")

    # 6. Retry -> real upgrade v1.0.0 -> v2.0.0, relaunch, and next-launch version check
    self.log("[EXE 6/6] Retrying signed EXE upgrade 1.0.0 -> 2.0.0 and verifying next launch...")
    ok_log = self.logs_dir / "exe_6_upgrade_installer.log"
    ok_status = self.logs_dir / "exe_6_upgrade_status.json"
    relaunch_log = self.logs_dir / "exe_6_relaunch.log"
    ok_feed = self.server.set_feed(
        "/exe/upgrade/releases.json",
        self.build_release_index(
            package_name=exe_setup.name,
            pkg_format="exe",
            signature=exe_sig,
            size=exe_setup.stat().st_size,
            installer_arguments=(
                f'/SILENT /MODE=install /DIR="{self.exe_install_dir}" '
                f'/LOG="{ok_log}" /STATUS="{ok_status}" '
                f'/RELAUNCH_URL="{relaunch_feed}" /RELAUNCH_KEY="{self.public_key}" '
                f'/RELAUNCH_LOG="{relaunch_log}"'
            ),
        ),
    )
    proc = self.run_app(
        installed_exe, ok_feed, self.public_key, install=True, label="exe_6_upgrade_app"
    )
    if (
        proc.returncode != 0
        or "current version: 1.0.0" not in proc.stdout
        or "update:          2.0" not in proc.stdout
        or "downloaded and signature verified" not in proc.stdout
        or "installer started" not in proc.stdout
    ):
      raise E2EFailure(f"EXE upgrade run did not succeed:\n{proc.stdout}\n{proc.stderr}")

    status = self.wait_for_json_file(ok_status, timeout=60.0)
    if status.get("exitCode") != 0 or not status.get("relaunched") or status.get("relaunchExitCode") != 0:
      raise E2EFailure(f"EXE installer did not complete/relaunch cleanly: {status}")

    if not self.server.wait_for_hit("/relaunch-exe/releases.json", expected_min=1, timeout=15.0):
      raise E2EFailure("EXE relaunched v2.0.0 binary never hit /relaunch-exe/releases.json")

    relaunch_text = read_text_best_effort(relaunch_log)
    if "current version: 2.0.0" not in relaunch_text or "up to date" not in relaunch_text:
      raise E2EFailure(f"EXE relaunch output did not confirm v2.0.0 up to date:\n{relaunch_text}")

    self.assert_app_version(installed_exe, "2.0.0", "after exe upgrade")
    marker = self.exe_install_dir / "version-marker.txt"
    if not marker.is_file() or "shipped in 2.0.0 (exe)" not in marker.read_text(encoding="utf-8"):
      raise E2EFailure("EXE upgrade did not write expected version-marker.txt")

    # Independent next-launch check
    next_launch = self.run_app(
        installed_exe, ok_feed, self.public_key, install=False, label="exe_6_next_launch"
    )
    if (
        next_launch.returncode != 0
        or "current version: 2.0.0" not in next_launch.stdout
        or "up to date" not in next_launch.stdout
    ):
      raise E2EFailure(
          f"EXE next-launch verification failed:\n{next_launch.stdout}\n{next_launch.stderr}"
      )
    self.log("PASS: Suite A (Windows EXE) verified 1.0.0 -> 2.0.0 upgrade, recovery, and relaunch")

  def run_msi_suite(self) -> None:
    self.log("=== Suite B: Windows MSI Installer E2E (WiX + msiexec) ===")
    wix_exe = find_wix_executable()
    self.log(f"Using WiX CLI: {wix_exe}")

    msi_v1 = self.build_msi_package(wix_exe, "1.0.0", self.app_v1, "shipped in 1.0.0 (msi)\n")
    msi_v2 = self.build_msi_package(wix_exe, "2.0.0", self.app_v2, "shipped in 2.0.0 (msi)\n")
    msi_v2_sig = self.sign_file(msi_v2)

    # Install baseline v1.0.0 MSI into isolated msi_install_dir
    self.log("[MSI 0/6] Installing baseline v1.0.0 MSI into isolated temp directory...")
    v1_install_log = self.logs_dir / "msi_0_install_v1.log"
    proc = run_checked(
        [
            "msiexec.exe",
            "/i",
            str(msi_v1),
            "/qn",
            "/norestart",
            f"INSTALLFOLDER={self.msi_install_dir}",
            "/L*v",
            str(v1_install_log),
        ],
        timeout=120,
    )
    if proc.returncode != 0:
      raise E2EFailure(f"Baseline MSI v1.0.0 install failed (exit {proc.returncode})")
    self.installed_msis.append(msi_v1)

    installed_msi_exe = self.msi_install_dir / "DazzleUpdaterE2E.exe"
    self.assert_app_version(installed_msi_exe, "1.0.0", "msi baseline v1.0.0")

    relaunch_feed = self.server.set_feed(
        "/relaunch-msi/releases.json",
        self.build_release_index(
            package_name=msi_v2.name,
            pkg_format="msi",
            signature=msi_v2_sig,
            size=msi_v2.stat().st_size,
            installer_arguments="/qn /norestart",
        ),
    )

    # 1. Wrong signature rejected
    self.log("[MSI 1/6] Wrong Ed25519 signature rejected...")
    wrong_sig_feed = self.server.set_feed(
        "/msi/wrong-sig/releases.json",
        self.build_release_index(
            package_name=msi_v2.name,
            pkg_format="msi",
            signature=msi_v2_sig,
            size=msi_v2.stat().st_size,
            installer_arguments=f'/qn /norestart INSTALLFOLDER="{self.msi_install_dir}"',
        ),
    )
    proc = self.run_app(
        installed_msi_exe,
        wrong_sig_feed,
        self.other_public_key,
        install=True,
        label="msi_1_wrong_sig",
    )
    if proc.returncode == 0 or "signature" not in (proc.stdout + proc.stderr):
      raise E2EFailure(
          f"MSI wrong-signature did not fail with `signature`: exit={proc.returncode}\n"
          f"{proc.stdout}\n{proc.stderr}"
      )
    self.assert_app_version(installed_msi_exe, "1.0.0", "after msi wrong-signature")

    # 2. Simulated user cancel (SIMULATE_CANCEL=1 launch condition)
    self.log("[MSI 2/6] Simulated MSI user cancel leaves v1.0.0 intact...")
    cancel_msi_log = self.logs_dir / "msi_2_cancel.log"
    cancel_feed = self.server.set_feed(
        "/msi/cancel/releases.json",
        self.build_release_index(
            package_name=msi_v2.name,
            pkg_format="msi",
            signature=msi_v2_sig,
            size=msi_v2.stat().st_size,
            installer_arguments=(
                f'/qn /norestart INSTALLFOLDER="{self.msi_install_dir}" '
                f'SIMULATE_CANCEL=1 /L*v "{cancel_msi_log}"'
            ),
        ),
    )
    proc = self.run_app(
        installed_msi_exe, cancel_feed, self.public_key, install=True, label="msi_2_cancel_app"
    )
    if proc.returncode != 0 or "installer started" not in proc.stdout:
      raise E2EFailure(f"MSI cancel handoff failed:\n{proc.stdout}\n{proc.stderr}")
    msi_rc = self.wait_for_msi_completion(cancel_msi_log)
    if msi_rc == 0:
      raise E2EFailure("MSI simulated cancel unexpectedly succeeded with exit 0")
    if "Simulated MSI user cancellation" not in read_text_best_effort(cancel_msi_log):
      raise E2EFailure("MSI cancel log missing simulated cancellation diagnostic message")
    self.assert_app_version(installed_msi_exe, "1.0.0", "after msi simulated cancel")

    # 3. Simulated installer failure (FAIL_INSTALL=1 -> exit 1603)
    self.log("[MSI 3/6] Simulated MSI installer failure (1603) leaves v1.0.0 intact...")
    fail_msi_log = self.logs_dir / "msi_3_fail.log"
    fail_feed = self.server.set_feed(
        "/msi/fail/releases.json",
        self.build_release_index(
            package_name=msi_v2.name,
            pkg_format="msi",
            signature=msi_v2_sig,
            size=msi_v2.stat().st_size,
            installer_arguments=(
                f'/qn /norestart INSTALLFOLDER="{self.msi_install_dir}" '
                f'FAIL_INSTALL=1 /L*v "{fail_msi_log}"'
            ),
        ),
    )
    proc = self.run_app(
        installed_msi_exe, fail_feed, self.public_key, install=True, label="msi_3_fail_app"
    )
    if proc.returncode != 0 or "installer started" not in proc.stdout:
      raise E2EFailure(f"MSI fail handoff failed:\n{proc.stdout}\n{proc.stderr}")
    msi_rc = self.wait_for_msi_completion(fail_msi_log)
    if msi_rc != ERROR_INSTALL_FAILURE:
      raise E2EFailure(f"MSI simulated failure expected {ERROR_INSTALL_FAILURE}, got {msi_rc}")
    self.assert_app_version(installed_msi_exe, "1.0.0", "after msi simulated failure")

    # 4. Permission denied (ACL deny-write on target dir -> msiexec fails with 1603 & rolls back)
    self.log("[MSI 4/6] Permission denied on MSI target dir fails cleanly without disturbing v1.0.0...")
    perm_msi_log = self.logs_dir / "msi_4_perm.log"
    msi_locked_dir = self.work_dir / "msi-locked"
    msi_locked_dir.mkdir(parents=True, exist_ok=True)
    perm_feed = self.server.set_feed(
        "/msi/perm/releases.json",
        self.build_release_index(
            package_name=msi_v2.name,
            pkg_format="msi",
            signature=msi_v2_sig,
            size=msi_v2.stat().st_size,
            installer_arguments=(
                f'/qn /norestart INSTALLFOLDER="{msi_locked_dir}" '
                f'/L*v "{perm_msi_log}"'
            ),
        ),
    )
    deny_directory_write(msi_locked_dir)
    self.acl_locked_dirs.append(msi_locked_dir)
    try:
      proc = self.run_app(
          installed_msi_exe, perm_feed, self.public_key, install=True, label="msi_4_perm_app"
      )
      if proc.returncode != 0 or "installer started" not in proc.stdout:
        raise E2EFailure(f"MSI permission-denied handoff failed:\n{proc.stdout}\n{proc.stderr}")
      msi_rc = self.wait_for_msi_completion(perm_msi_log)
      if msi_rc != ERROR_INSTALL_FAILURE:
        raise E2EFailure(
            f"MSI permission-denied expected {ERROR_INSTALL_FAILURE}, got {msi_rc}"
        )
    finally:
      restore_directory_acl(msi_locked_dir)
      if msi_locked_dir in self.acl_locked_dirs:
        self.acl_locked_dirs.remove(msi_locked_dir)
    self.assert_app_version(installed_msi_exe, "1.0.0", "after msi permission denied rollback")

    # 5. Retry -> real MSI MajorUpgrade 1.0.0 -> 2.0.0 + CustomAction relaunch
    self.log("[MSI 5/6] Retrying signed MSI MajorUpgrade 1.0.0 -> 2.0.0 via msiexec /i...")
    ok_msi_log = self.logs_dir / "msi_5_upgrade.log"
    ok_feed = self.server.set_feed(
        "/msi/upgrade/releases.json",
        self.build_release_index(
            package_name=msi_v2.name,
            pkg_format="msi",
            signature=msi_v2_sig,
            size=msi_v2.stat().st_size,
            installer_arguments=(
                f'/qn /norestart INSTALLFOLDER="{self.msi_install_dir}" '
                f'RELAUNCH_ON_INSTALL=1 RELAUNCH_URL="{relaunch_feed}" '
                f'RELAUNCH_KEY="{self.public_key}" /L*v "{ok_msi_log}"'
            ),
        ),
    )
    proc = self.run_app(
        installed_msi_exe, ok_feed, self.public_key, install=True, label="msi_5_upgrade_app"
    )
    if (
        proc.returncode != 0
        or "current version: 1.0.0" not in proc.stdout
        or "update:          2.0" not in proc.stdout
        or "downloaded and signature verified" not in proc.stdout
        or "installer started" not in proc.stdout
    ):
      raise E2EFailure(f"MSI upgrade run did not succeed:\n{proc.stdout}\n{proc.stderr}")

    self.installed_msis.append(msi_v2)
    msi_rc = self.wait_for_msi_completion(ok_msi_log, timeout=120.0)
    if msi_rc != 0:
      raise E2EFailure(f"MSI MajorUpgrade returned non-zero status {msi_rc}")

    # 6. Verify MSI relaunch probe, replaced binary VERSIONINFO, marker, and next-launch check
    self.log("[MSI 6/6] Verifying MSI relaunch probe and next-launch version check...")
    if not self.server.wait_for_hit("/relaunch-msi/releases.json", expected_min=1, timeout=20.0):
      raise E2EFailure("MSI CustomAction relaunched v2.0.0 binary never hit /relaunch-msi/releases.json")

    self.assert_app_version(installed_msi_exe, "2.0.0", "after msi upgrade")
    marker = self.msi_install_dir / "version-marker.txt"
    if not marker.is_file() or "shipped in 2.0.0 (msi)" not in marker.read_text(encoding="utf-8"):
      raise E2EFailure("MSI upgrade did not replace version-marker.txt with v2.0.0 marker")

    next_launch = self.run_app(
        installed_msi_exe, ok_feed, self.public_key, install=False, label="msi_6_next_launch"
    )
    if (
        next_launch.returncode != 0
        or "current version: 2.0.0" not in next_launch.stdout
        or "up to date" not in next_launch.stdout
    ):
      raise E2EFailure(
          f"MSI next-launch verification failed:\n{next_launch.stdout}\n{next_launch.stderr}"
      )
    self.log("PASS: Suite B (Windows MSI) verified 1.0.0 -> 2.0.0 MajorUpgrade, recovery, and relaunch")

  def dump_diagnostics(self) -> None:
    print("\n================ WINDOWS INSTALL E2E DIAGNOSTICS ================", file=sys.stderr)
    print(f"Work dir: {self.work_dir}", file=sys.stderr)
    for log_file in sorted(self.logs_dir.glob("*")):
      if not log_file.is_file():
        continue
      content = read_text_best_effort(log_file)
      lines = content.splitlines()
      if len(lines) > 80:
        snippet = "\n".join(lines[-80:])
        header = f"--- {log_file.name} (last 80 of {len(lines)} lines) ---"
      else:
        snippet = content
        header = f"--- {log_file.name} ---"
      print(header, file=sys.stderr)
      print(snippet, file=sys.stderr)
    print("=================================================================\n", file=sys.stderr)

  def cleanup(self) -> None:
    for locked in list(self.acl_locked_dirs):
      restore_directory_acl(locked)
    restore_directory_acl(self.exe_install_dir)
    restore_directory_acl(self.msi_install_dir)

    self.server.stop()

    # Uninstall any installed test MSI products cleanly (reverse order: v2 then v1).
    for msi_path in reversed(self.installed_msis):
      if msi_path.is_file():
        subprocess.run(
            ["msiexec.exe", "/x", str(msi_path), "/qn", "/norestart"],
            capture_output=True,
            text=True,
            errors="replace",
            timeout=60,
        )

    # Remove per-run HKCU registry key if still present.
    subprocess.run(
        ["reg.exe", "delete", f"HKCU\\Software\\DazzleUpdaterE2E\\{self.run_id}", "/f"],
        capture_output=True,
        text=True,
        errors="replace",
    )

    if not self.keep_work_dir:
      for _ in range(10):
        try:
          shutil.rmtree(self.work_dir)
          break
        except OSError:
          time.sleep(0.3)

  def run(self) -> int:
    try:
      self.gen_keys()
      self.server.start()
      self.log(f"Local signed release-index server listening on 127.0.0.1:{self.server.port} (arch={self.arch})")

      if self.suite in ("all", "exe"):
        self.run_exe_suite()
      if self.suite in ("all", "msi"):
        self.run_msi_suite()

      self.log("ALL WINDOWS INSTALL E2E CHECKS PASSED")
      return 0
    except Exception as exc:
      print(f"FAIL: {exc}", file=sys.stderr)
      self.dump_diagnostics()
      return 1
    finally:
      self.cleanup()


def main() -> int:
  parser = argparse.ArgumentParser(description="Windows EXE and MSI end-to-end install test")
  parser.add_argument("--app-v1", required=True, help="Path to v1.0.0 DazzleUpdaterE2E binary")
  parser.add_argument("--app-v2", required=True, help="Path to v2.0.0 DazzleUpdaterE2E binary")
  parser.add_argument("--exe-installer", required=True, help="Path to windows_e2e_exe_installer.exe")
  parser.add_argument("--signer", required=True, help="Path to fixture_signer.exe")
  parser.add_argument("--wxs", required=True, help="Path to WiX installer.wxs")
  parser.add_argument("--suite", choices=("all", "exe", "msi"), default="all")
  parser.add_argument("--keep-work-dir", action="store_true", help="Preserve temp dir for debugging")
  args = parser.parse_args()
  return WindowsE2ERunner(args).run()


if __name__ == "__main__":
  sys.exit(main())
