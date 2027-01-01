# Windows EXE and MSI End-to-End Install Tests

This directory holds the repeatable, self-contained Windows end-to-end installation test
suite registered as the opt-in CTest entry `dazzle_updater_windows_install_e2e`
(labeled `e2e`). Normal unit tests (`dazzle_updater_tests`) never invoke real installers.

## What is built and tested

- **`windows_e2e_app_v1` / `windows_e2e_app_v2`**: the repository's real
  `core/examples/updater_example/main.cpp` compiled with Win32 `VERSIONINFO` resources
  (`ProductVersion = "1.0.0"` and `"2.0.0"`), so `AppVersionFromPlatform()` reads the
  version directly from the installed binary.
- **`windows_e2e_exe_installer`**: a self-contained Win32 silent installer EXE into which
  the harness embeds `windows_e2e_app_v2.exe` (`RT_RCDATA` resource `101`) and a version
  marker (`102`) before signing with `fixture_signer` (Ed25519).
- **`installer.wxs`**: a WiX v4/v5 per-user MSI (`Scope="perUser"`, `<MajorUpgrade>`)
  built at test time for `1.0.0` and `2.0.0` with a unique per-run `UpgradeCode`, signed
  with `fixture_signer`, installed and upgraded through `msiexec.exe /i`, and cleanly
  uninstalled via `msiexec.exe /x` on teardown.

## Automated scenarios

### Suite A — EXE installer (`installerArguments` -> `ShellExecuteExW`)
1. **Wrong Ed25519 public key**: rejected during download verification with error code
   `signature`; installed binary stays at `1.0.0`.
2. **Tampered EXE package**: 1-byte flip after signing rejected during download
   verification with error code `signature`; installed binary stays at `1.0.0`.
3. **User cancel (`/MODE=cancel`)**: installer exits with `1223` (`ERROR_CANCELLED`);
   installed binary stays at `1.0.0`.
4. **Permission denied (ACL deny-write)**: target directory write-denied with `icacls`;
   installer fails with `5` (`ERROR_ACCESS_DENIED`) without corrupting `1.0.0`, then ACL
   is restored.
5. **Installer failure (`/MODE=fail`)**: installer exits with `1603`
   (`ERROR_INSTALL_FAILURE`); installed binary stays at `1.0.0`.
6. **Retry and upgrade**: signed `2.0.0` EXE replaces `DazzleUpdaterE2E.exe`, relaunches
   it against the local server, and both the relaunch log and an explicit next launch
   confirm `VERSIONINFO ProductVersion == 2.0.0`, `current version: 2.0.0`, and
   `up to date`.

### Suite B — MSI installer (`msiexec.exe /i` MajorUpgrade)
1. **Baseline v1.0.0**: installed via `msiexec /i` into an isolated temp `INSTALLFOLDER`.
2. **Wrong Ed25519 public key**: rejected with `signature`; binary stays at `1.0.0`.
3. **Simulated user cancel (`SIMULATE_CANCEL=1`)**: MSI launch condition aborts cleanly;
   binary stays at `1.0.0`.
4. **Simulated installer failure (`FAIL_INSTALL=1`)**: `msiexec` exits `1603`; binary
   stays at `1.0.0`.
5. **Permission denied (ACL deny-write)**: target directory write-denied; `msiexec` fails
   and rolls back cleanly, leaving `1.0.0` intact; ACL is restored.
6. **Retry and MajorUpgrade**: signed `2.0.0` MSI upgrades `1.0.0 -> 2.0.0`, executes its
   post-`InstallFinalize` `RelaunchApp` custom action against the local server, and an
   explicit next launch confirms `VERSIONINFO ProductVersion == 2.0.0`,
   `current version: 2.0.0`, and `up to date`.

## Prerequisites and how to run

Requires Windows with CMake, Visual Studio/MSVC, Python 3, and WiX v4/v5 (`wix.exe`, e.g.
`dotnet tool install --global wix`).

```powershell
cmake -S core -B core/build -DDAZZLE_WITH_UPDATER_UI=OFF -DBUILD_TESTING=ON
cmake --build core/build --config Release --target fixture_signer windows_e2e_app_v1 windows_e2e_app_v2 windows_e2e_exe_installer
ctest --test-dir core/build -C Release -R dazzle_updater_windows_install_e2e --output-on-failure
```

To run only normal unit tests without triggering real installs:

```powershell
ctest --test-dir core/build -C Release -R dazzle_updater_tests --output-on-failure
# or exclude all e2e-labeled tests:
ctest --test-dir core/build -C Release -LE e2e --output-on-failure
```

## Isolation, diagnostics, and cleanup

- Each run creates a fresh temp workspace, redirects `LOCALAPPDATA`, `TEMP`, and `TMP`
  for every `DazzleUpdaterE2E.exe` process so `%LOCALAPPDATA%\dazzle_updater` is untouched,
  and uses a unique `UpgradeCode` and `HKCU\Software\DazzleUpdaterE2E\<run-id>` key.
- On any failure, `run_e2e.py` dumps the HTTP server log, app stdout/stderr logs, EXE
  installer logs/status JSONs, and MSI verbose log tails to stderr before cleanup.
- Pass `--keep-work-dir` when invoking `run_e2e.py` directly to inspect temp artifacts.

## Manual OS-interactive checks (cannot be automated in headless/Session 0 CI)

UAC elevation prompts and interactive installer wizards cannot be clicked from non-interactive
Session 0 SSH/CI runs. Run these in an interactive Windows desktop session as a standard
(non-elevated) user against a per-machine / `requireAdministrator` EXE or MSI served by
`tools/test_server/server.py`:

| Check | Interactive step | Expected result |
| --- | --- | --- |
| UAC denied ("No") | Trigger update to an elevated EXE/MSI; click **No** on the UAC prompt | `ShellExecuteExW` fails with `ERROR_CANCELLED` (`1223`); `dazzle_updater` reports error code `permission` (`the installer was not allowed to run`), host stays open at `1.0.0`. |
| UAC retry ("Yes") | Retry **Install Update** without restarting the app; click **Yes** on the UAC prompt | Elevated installer starts, replaces the app with `2.0.0`, and next launch reports `2.0.0` (`up to date`). |
| Interactive wizard Cancel | Use a non-silent EXE/MSI installer; click **Cancel** inside the installer UI | Installer exits cleanly (`1223` / `1602`); application remains intact at `1.0.0` and re-checking still offers `2.0.0`. |
