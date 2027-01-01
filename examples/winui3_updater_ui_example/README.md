# WinUI3UpdaterExample

A host application for dazzle updater's update windows on Windows. **The windows are the module's**:
`core/src/platform/windows/updater_ui_backend_winui3.cpp` implements the same `UiBackend`
seam macOS (AppKit) and Linux (GTK 4) implement, driven by the shared state machine, the
shared content builder and core's own wording — Simplified Chinese included. This example is
what an application that uses that module looks like: its own name, its own window, and one
call.

```
App.xaml / App.xaml.cs   the application: starts WinUI and calls UpdaterUI
HostWindow.cs            the host window and its check and preview actions
Preview.cs               the offline preview menu
preview_bridge.cpp       example-only bridge to the shared preview entries
Core.cs                  every touch of the generated C# binding, in one place
Startup.cs               the log, and what core answers through the C ABI at startup
WinUI3UpdaterUiExample.csproj
```

The project reference is what builds `core/` with CMake; a plain reference beside it is what
makes the binding a runtime asset of this app (`CopyLocalLockFileAssemblies`).

## Build and run

Needs the .NET SDK (9 or 8), CMake, and — for the first restore — network access to NuGet:
the Windows App SDK and the Windows SDK build tools are
`PackageReference`s. Nothing has to be installed: the app is **unpackaged**
(`WindowsPackageType=None`) and **self-contained** (`WindowsAppSDKSelfContained=true`), so the
Windows App Runtime travels in the output.

```powershell
dotnet build WinUI3UpdaterUiExample.csproj -c Release
.\bin\Release\net9.0-windows10.0.26100.0\win-x64\WinUI3UpdaterExample.exe
```

`DAZZLE_DEMO_CHECK=1` makes the host check on launch, `DAZZLE_DEMO_CHECK=background` makes it
check silently (which is what shows the permission question the first time),
`DAZZLE_DEMO_THEME=dark` asks for the dark theme, and `DAZZLE_WINDOWS_UI_LOG=1` makes the
Windows backend write what it did to `%TEMP%\dazzle-winui3-backend.log`. The app's own log is
`%TEMP%\dazzle-winui3-example.log`.

### Offline preview

Choose **UI Preview** (界面预览) to open any of the
[shared preview states](../../core/examples/updater_ui_example/README.md#offline-preview)
in a real WinUI 3 window. Leave `DAZZLE_DEMO_CHECK` unset to start without a check.
The example builds its own native DLL under `obj/native` with two private preview
entry points. The regular C# package and its public API are unchanged.

### Against a local feed

Without a feed a check ends in the Error window. Three variables point the updater at a signed
release index (`specs/release-index.md`). The [shared test server](../../tools/test_server/README.md)
provides a browser console with 21 scenarios, and can run locally with `--feed` or on another
machine with `--host` and `--base-url`. Copy its printed URL and public key:

```powershell
$env:DAZZLE_DEMO_FEED = "http://127.0.0.1:8765/releases.json"
$env:DAZZLE_DEMO_PUBLIC_KEY = "<the Ed25519 public key, Base64>"
$env:DAZZLE_DEMO_VERSION = "1.0.0"      # the version the index is compared with
```

An `exe` or `msi` asset for `windows`/`x64` then goes through every window: Available,
Downloading, Ready, and — on Install and Relaunch — the installer is started and the host is
asked to close.

### On a remote machine

With the [`remote-hosts`](../../.agents/skills/remote-hosts/SKILL.md) skill, GUI work needs
`--gui`: the plain SSH session is Windows session 0, where nothing can create a window.

```bash
R=.agents/skills/remote-hosts/scripts/remote.py
$R win-box setup
$R win-box run --gui --timeout 1800 build.ps1     # dotnet build → CMake builds core/ → the app
$R win-box run --gui --timeout 300 run.ps1        # starts the .exe and captures the screen
$R win-box pull winui3-<state>.png ./            # the capture, back here
```

Building core on Windows needs the Windows App SDK payload and C++/WinRT's projections:
`core/src/CMakeLists.txt` finds the component packages under the NuGet global packages
folder, generates the projections with the newest Windows SDK's `cppwinrt`, and links
`windowsapp.lib` and the components' native libraries. It leaves the backend file out when
the payload is not there, exactly as Linux does without GTK 4 — and then the cross-platform
backend answers that this build has no windows.

## What the host must do, and why

XAML in a process belongs to the thread that started the `Application`, so the first check
runs on the host's XAML thread. Core discovers that thread and creates its
own message-only Win32 window for dispatch. Check results, download progress and installation
completion reach that thread through its normal message loop. The example needs no timer,
manual redraw calls or COM handles. Later checks can run on any thread.

`HostWindow.cs` builds only the example application's window and calls the C# binding.
The update windows' layout, styling, Markdown rendering and scheduling all live in core.

## Looking at the windows

Screenshots are not kept in the repository: `run.ps1` captures each window to
`winui3-<state>.png` beside this file (ignored by git), and the Available, Checking,
Downloading, Error and Permission windows can be compared with the prototype and with the
macOS and Linux renderings state by state.

To check the permission prompt at **150% display scaling** (144 DPI), use **Reset Demo**
if the question has already been answered, close the app, and relaunch with
`$env:DAZZLE_DEMO_CHECK = 'background'`. Check both buttons after the window settles.
Their lower borders and rounded corners should be visible above roughly 30 physical
pixels of bottom padding, including when the description wraps onto multiple lines.

## Known limits

- **The host must be DPI aware.** `app.manifest` declares `PerMonitorV2`, as the WinUI 3
  template does; without it Windows renders the process at 100 % and stretches it, and every
  window is blurry.
- **No minimum size for the update window yet.** It resizes when it has notes, but the
  backend does not set the spec's 462 × 150 minimum.
- **`core/tools/updater_ui_preview` has no Windows driver.** Use **UI Preview** for interactive
  inspection or a signed feed for a real update.

## Windows EXE and MSI End-to-End Install Tests

Core includes a repeatable, isolated Windows end-to-end install test suite under
[`core/tests/windows_install_e2e/`](../../core/tests/windows_install_e2e/README.md) that
verifies real `1.0.0 -> 2.0.0` upgrades, relaunches, next-launch version checks, and
failure/recovery paths for **both** `.exe` and `.msi` installers against a local Ed25519
signed HTTP release index.

### Prerequisites

- CMake and Visual Studio (MSVC)
- Python 3
- WiX Toolset v4/v5 (`wix.exe`, e.g. `dotnet tool install --global wix`) for building the
  per-user MSI fixtures

### Build and run

```powershell
cmake -S core -B core/build -DDAZZLE_WITH_UPDATER_UI=OFF -DBUILD_TESTING=ON
cmake --build core/build --config Release --target fixture_signer windows_e2e_app_v1 windows_e2e_app_v2 windows_e2e_exe_installer
ctest --test-dir core/build -C Release -R dazzle_updater_windows_install_e2e --output-on-failure
```

Normal unit tests (`dazzle_updater_tests`) never launch external installers and can be run
independently:

```powershell
ctest --test-dir core/build -C Release -LE e2e --output-on-failure
```

### What the automated test verifies

- **Isolation & cleanup**: runs in a unique temp directory with redirected `LOCALAPPDATA`
  cache, unique per-run MSI `UpgradeCode` and HKCU key, and automatically resets ACLs and
  uninstalls test MSIs (`msiexec /x`) in `finally`.
- **EXE suite**: wrong Ed25519 key rejected (`signature`), tampered EXE rejected
  (`signature`), user cancel (`1223`), ACL write-denied permission error (`5`), installer
  failure (`1603`), and retry upgrading `1.0.0 -> 2.0.0` with relaunch and next-launch
  `VERSIONINFO` (`ProductVersion == 2.0.0`) + `up to date` verification.
- **MSI suite**: baseline `1.0.0` per-user MSI install, wrong Ed25519 key (`signature`),
  simulated cancel (`SIMULATE_CANCEL=1`), simulated failure (`FAIL_INSTALL=1` / `1603`),
  ACL write-denied rollback, and retry performing a real `msiexec /i` `MajorUpgrade` to
  `2.0.0` with post-`InstallFinalize` relaunch and next-launch verification.
- **Diagnostics**: on failure, the harness dumps the HTTP server log, app outputs, EXE
  installer logs/status JSONs, and MSI verbose log tails to stderr.

### Manual UAC and OS-interactive checks

UAC elevation dialogs and interactive installer wizards cannot be automated in headless
Session 0 SSH/CI runs. To verify them on a desktop Windows session (signed in as a standard
non-elevated user):

1. Serve a signed `requireAdministrator` EXE or per-machine MSI via
   `tools/test_server/server.py` and launch `WinUI3UpdaterExample.exe` with
   `DAZZLE_DEMO_FEED`, `DAZZLE_DEMO_PUBLIC_KEY`, and `DAZZLE_DEMO_VERSION=1.0.0`.
2. **UAC denied**: click **Install Update** -> **Install and Relaunch**, then choose **No**
   on the Windows UAC prompt.
   - *Expected*: `ShellExecuteExW` fails with `ERROR_CANCELLED` (`1223`), core reports error
     code `permission`, the host app stays open at `1.0.0`, and the Error window offers retry.
3. **UAC retry**: retry the install and choose **Yes** on the UAC prompt.
   - *Expected*: the elevated installer starts, replaces the application with `2.0.0`, and
     relaunching the app reports `2.0.0` (`up to date`).
4. **Interactive wizard cancel**: repeat with a non-silent installer and click **Cancel**
   inside the installer wizard.
   - *Expected*: the installer exits without modifying the installed files; relaunching the
     app still reports `1.0.0` and re-checking offers `2.0.0` again.
