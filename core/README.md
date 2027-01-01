# dazzle updater

A cross-platform software update framework with its own API: `Updater` finds a new version
through a data source, downloads and verifies it, and hands it to the platform installer.
The default source reads dazzle updater's own [release index](../specs/release-index.md); an
optional `AppcastSource` will read Sparkle appcasts. It is a C++17 library with a C ABI
for bindings.

**Platform status**: macOS, Windows, and Linux have desktop implementations; iOS, Android,
and OHOS currently compile the cross-platform fallback seams (`foundation/*_default.cpp`)
and report `"not supported on this platform"` (`"unsupported-platform"`). See
[specs/updater.md](../specs/updater.md) and [specs/updater-ui.md](../specs/updater-ui.md)
for the full contract.

## Platform Capabilities

| Platform | Check & Download (HTTP) | Install & Package Formats | Open Store | Built-in `UpdaterUI` | Preference Persistence | Optional Dependencies & Host Conditions | Verification Scope |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **macOS** | ✅ `NSURLSession` | ✅ `zip` (single `.app`, `CFBundleIdentifier` check, detached swap + `open` relaunch) | ✅ LaunchServices (`CoreServices`) | ✅ AppKit | ✅ `NSUserDefaults` | `DAZZLE_WITH_UPDATER_UI=ON` links `AppKit`; install needs writable parent dir and no App Translocation | Verified locally via `make test` (`dazzle_updater_tests`, `dazzle_updater_macos_install_e2e`, `test_server.py`, 5 bindings) and `DAZZLE_WITH_UPDATER_UI=OFF`; interactive demos `make demo` / `make swiftui-smoke` exist |
| **Windows** | ✅ WinHTTP | ✅ `exe`, `msi` (`ShellExecuteExW` / `msiexec /i` + `installerArguments`; external installer owns replacement & relaunch) | ✅ `ShellExecuteExW` | ⚠️ WinUI 3 | ✅ `HKCU\Software\{Company}\{App}\dazzle_updater` (kept even without WinUI 3) | Built-in UI compiles only when Windows App SDK 1.8 NuGet + `Windows.winmd` + `cppwinrt.exe` are found (`DAZZLE_WINDOWS_WINUI3_AVAILABLE=ON`); requires WinUI 3 host (first check on XAML UI thread, `PerMonitorV2` manifest); `DAZZLE_WITH_UPDATER_UI=OFF` drops registry persistence back to in-memory | Verified on Windows (`dazzle_updater_tests` including cross-process registry persistence & language fallback, with WinUI 3 enabled and `DAZZLE_WITH_UPDATER_UI=OFF`); host example `examples/winui3_updater_ui_example` exists |
| **Linux** | ⚠️ `libcurl` | ✅ `zip` (single top-level dir containing running executable; detached swap + restart) | ✅ `xdg-open` (HTTPS fallback) | ⚠️ GTK 4 | ✅ `$XDG_CONFIG_HOME/dazzle/<app>.conf` (kept even without GTK 4) | `libcurl` (`DAZZLE_LINUX_HTTP_AVAILABLE`) required for check/download; `gtk4` (`DAZZLE_LINUX_GTK4_AVAILABLE`) + initialized GTK 4 host main loop required for UI; install needs system `unzip` and writable parent dir | Unit test, E2E script (`dazzle_updater_linux_install_e2e`), demo (`make demo-linux`), and preview tool (`core/tools/updater_ui_preview`) exist; must be executed on a Linux host |
| **iOS** | ❌ Default fallback | ❌ Default fallback | ❌ Default fallback | ❌ Default fallback | ❌ In-memory default | No `platform/ios/` files yet; all `Updater` actions return `false` (`unsupported-platform`), `UpdaterUI` returns `false` | Not implemented or verified on iOS yet |
| **Android** | ❌ Default fallback | ❌ Default fallback | ❌ Default fallback | ❌ Default fallback | ❌ In-memory default | No `platform/android/` files yet; all `Updater` actions return `false` (`unsupported-platform`), `UpdaterUI` returns `false` | Not implemented or verified on Android yet |
| **OHOS** | ❌ Default fallback | ❌ Default fallback | ❌ Default fallback | ❌ Default fallback | ❌ In-memory default | No `platform/ohos/` files yet; all `Updater` actions return `false` (`unsupported-platform`), `UpdaterUI` returns `false` | Not implemented or verified on OHOS yet |

## Installation

Requires CMake 3.10+ and a C++17 compiler.

```cmake
add_subdirectory(dazzle_updater)
target_link_libraries(your_app PRIVATE dazzle_updater)
```

Options:

| Option | Default | Effect |
| --- | --- | --- |
| `DAZZLE_STORE_ONLY` | `OFF` | macOS only. Keep index checks and App Store / TestFlight prompts, exclude package downloads and installation. See [store builds](#macos-store-builds). |
| `DAZZLE_BUILD_SHARED` | `OFF` | Build a shared library instead of a static one |
| `DAZZLE_BUILD_CLI` | `ON` | Build the `dazzle-updater` release signing, index generation, and preflight CLI (`core/tools/cli/`, automatically disabled when `DAZZLE_STORE_ONLY=ON`). See [core/tools/cli/README.md](tools/cli/README.md) |
| `DAZZLE_WITH_UPDATER_UI` | `ON` | Build `UpdaterUI`'s platform windows and preference stores. `OFF` excludes `platform/<os>/updater_ui_*`, the Markdown renderer (`md4c`), and system UI frameworks (`AppKit`, WinUI 3/`windowsapp`/`user32`/`gdi32`, `GTK 4`). The cross-platform state machine, wording table, C ABI, and fallback seams stay compiled with identical symbols: `UpdaterUI::CheckForUpdates*()` returns `false` and preferences remain in memory only ([spec](../specs/updater-ui.md)) |

## macOS store builds

From the repository root, use a separate CMake output directory. Tests require
Python 3 and the macOS command line tools.

```sh
cmake -S core -B core/build/store -DDAZZLE_STORE_ONLY=ON -DDAZZLE_BUILD_SHARED=ON
cmake --build core/build/store --parallel
ctest --test-dir core/build/store --output-on-failure
sh core/tests/check_store_binary.sh core/build/store/src/libdazzle_updater.dylib
```

The checker also accepts a static archive. It checks the unstripped binary for
ABI entry points and rejects package, file transfer and installer helper symbols
and strings. The loopback test drives both distributions through manual and
background checks, recording UI actions and intercepting URL opens.

Configure the release index URL and select `appstore`, `testflight` or
[`apple-auto`](../bindings/swift/README.md#one-macos-build-for-both-apple-stores).
For automatic resolution, set the numeric App Store ID with `SetStoreAppId()`
and the TestFlight code with `SetTestFlightInviteCode()` before checking.
Only the host target for the verified distribution is used. An empty distribution, `standalone` or `msstore` fails
with `invalid-distribution` before the request. Missing index URLs fail with
`invalid-index`. Store entries ignore package assets. The download and install
ABI calls remain available and return false. Automatic download controls are
disabled. See the [sandboxed Swift example](../bindings/swift/README.md#sandboxed-macos-store-application).

## Quick Start

```cpp
#include <iostream>
#include "dazzle_updater.h"

int main() {
  dazzle_updater::ReleaseIndexSource::GetInstance().SetUrl("https://example.com/myapp/releases.json");

  auto& updater = dazzle_updater::Updater::GetInstance();
  updater.SetPublicKey("pfIShU4dEXqPd5ObYNfDBiQWcXozk7estwzTnF9BamQ=");

  // CheckForUpdates(), DownloadUpdate() and InstallUpdate() block, so call them from a
  // worker thread; read the result on the UI thread.
  if (updater.CheckForUpdates() && updater.IsUpdateAvailable()) {
    std::cout << updater.GetUpdateDisplayVersion() << "\n";
  }
}
```

### Built-in interface

An application that would rather not draw the update interface itself can use `UpdaterUI`:
the same round, in the platform's own windows, with the same source and public key
configured on `Updater` ([spec](../specs/updater-ui.md)).

```cpp
auto& ui = dazzle_updater::UpdaterUI::GetInstance();
ui.SetAccentColor("#7C3AED");        // optional, also works while a window is open
ui.CheckForUpdatesInBackground();    // after start-up
ui.CheckForUpdates();                // "Check for Updates…"
```

The accent applies to the update windows only. Use a six-digit sRGB colour (`#RRGGBB`)
or call `ui.SetAccentColor("")` to restore the platform theme. Invalid values leave the
setting unchanged. Open windows update in place. The accent covers
default buttons, check boxes, links and progress bars, including indeterminate progress.

## Examples

```bash
cmake -S . -B build
cmake --build build
./build/examples/updater_example/updater_example https://example.com/myapp/releases.json <public-key>
./build/examples/updater_c_example/updater_c_example https://example.com/myapp/releases.json <public-key>
```

`examples/updater_ui_example` is the one to run to *see* the module. It is a macOS
application bundle that shows the built-in windows; `demo.sh` next to it builds a local,
signed release of the example itself and runs it, so the whole round can be clicked
through — including "Install and Update", which replaces the demo bundle in place and
relaunches it:

```bash
make demo          # from the repository root; or, from core/:
./examples/updater_ui_example/demo.sh
```

## Tests & Verification

From the repository root:

```bash
# Generated files, core unit tests, platform E2E (when registered), HTTP scenario tests,
# C/C++ examples, and all 5 language bindings:
make test

# Real HTTP scenario suite against updater_example (network, signature, channel/distribution, Accept-Language):
make test-server-test
```

From `core/`:

```bash
# Core unit tests (all platforms):
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build -R dazzle_updater_tests --output-on-failure

# Verify DAZZLE_WITH_UPDATER_UI=OFF build (no AppKit / WinUI 3 / GTK 4 / md4c):
cmake -S . -B build-no-ui -DDAZZLE_WITH_UPDATER_UI=OFF -DBUILD_TESTING=ON
cmake --build build-no-ui
ctest --test-dir build-no-ui -R dazzle_updater_tests --output-on-failure

# macOS end-to-end bundle replacement & relaunch (macOS host):
ctest --test-dir build -R dazzle_updater_macos_install_e2e --output-on-failure

# Linux end-to-end directory replacement & restart (Linux host with libcurl + unzip):
ctest --test-dir build -R dazzle_updater_linux_install_e2e --output-on-failure
```

Note the distinction between script presence and execution: `dazzle_updater_macos_install_e2e`
and `dazzle_updater_linux_install_e2e` only register and run on their respective host OSes,
and Windows WinUI 3 / installer flows must be compiled and verified on a Windows host.

## Contributing

This library is developed as the `core/` directory of the dazzle updater workspace, next to its
language bindings and design specs. See the [workspace README](../README.md).
