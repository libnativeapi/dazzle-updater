# platform

One directory per platform: `macos`, `windows`, `linux`, `android`, `ios`, `ohos`.
The build compiles only the current platform's directory (see `../CMakeLists.txt`).

A platform file implements one *seam*, and the seam decides its name:

| File | Implements | Declared in |
|---|---|---|
| `<seam>_<os>.<ext>` | the platform seam of that name | `../foundation/<seam>.h` |

Every seam has a cross-platform default (`../foundation/<seam>_default.cpp`) that the build
compiles when the platform directory has no file for it — or when an optional dependency
or `-DDAZZLE_WITH_UPDATER_UI=OFF` filters it out. So a platform only needs files for the
behavior it really implements: `android/`, `ios/`, and `ohos/` currently have no directory
or files at all and use all four fallback defaults.

## What is here

| Platform | Files | Optional Dependencies / Fallbacks |
|---|---|---|
| **macOS** | `http_macos.mm` (`NSURLSession`); `system_macos.mm` (bundle version/name, arch, OS version, cache dir, `zip` `.app` install with detached helper, `LSOpenCFURLRef` store opening); `updater_ui_backend_macos.mm` (AppKit windows); `updater_ui_preferences_macos.mm` (`NSUserDefaults` + preferred languages) | `DAZZLE_WITH_UPDATER_UI=OFF` excludes both `updater_ui_*` files and `AppKit`, falling back to `updater_ui_backend_default.cpp` and `updater_ui_preferences_default.cpp` (in-memory). |
| **Windows** | `http_windows.cpp` (WinHTTP); `system_windows.cpp` (`VERSIONINFO` ProductVersion/ProductName, `RtlGetVersion`, `%LOCALAPPDATA%` cache dir, `exe`/`msi` install and store opening via `ShellExecuteExW`); `updater_ui_backend_winui3.cpp` (WinUI 3 windows on the host XAML thread); `updater_ui_preferences_windows.{h,cpp}` (`HKCU` registry preferences + Win32 MUI preferred UI languages) | `updater_ui_backend_winui3.cpp` compiles only when `DAZZLE_WITH_UPDATER_UI=ON` and Windows App SDK 1.8 + `Windows.winmd` + `cppwinrt.exe` are found (`DAZZLE_WINDOWS_WINUI3_AVAILABLE=ON`). Without WinUI 3, `updater_ui_preferences_windows.cpp` stays compiled; with `DAZZLE_WITH_UPDATER_UI=OFF`, all `updater_ui_*` files and `advapi32` are excluded and preferences become in-memory. |
| **Linux** | `http_linux.cpp` (libcurl); `system_linux.cpp` (`uname` arch, `/etc/os-release` version, XDG cache dir, `zip` directory swap with detached helper, `xdg-open` store opening); `updater_ui_backend_linux.cpp` and `updater_ui_notes_linux.{h,cpp}` (GTK 4 windows + Markdown → `GtkTextBuffer`); `updater_ui_preferences_linux.cpp` (`$XDG_CONFIG_HOME/dazzle/<app>.conf`) | `http_linux.cpp` compiles only when `libcurl` is found (`DAZZLE_LINUX_HTTP_AVAILABLE=ON`); without it, `http_default.cpp` takes over and `SystemSupportsCheck()` / `SystemSupportsDownload()` return `false`. GTK 4 files compile only when `DAZZLE_WITH_UPDATER_UI=ON` and `gtk4` is found (`DAZZLE_LINUX_GTK4_AVAILABLE=ON`). Without GTK 4, `updater_ui_preferences_linux.cpp` stays compiled; with `DAZZLE_WITH_UPDATER_UI=OFF`, all `updater_ui_*` files are excluded and preferences become in-memory. |
| **iOS / Android / OHOS** | *(none yet)* | All four seams compile `foundation/*_default.cpp`: every `Updater` action returns `false` (`unsupported-platform`), `UpdaterUI` returns `false`, and preferences live in memory only. |

## Adding or extending a platform

Provide only the seams the platform implements:

- `http_<os>.*` — implements `HttpClient::Impl` and `HttpIsAvailable()` (`../foundation/http.h`)
- `system_<os>.*` — reports capabilities (`SystemSupportsCheck()`, `SystemSupportsDownload()`,
  `SystemSupportsInstall()`), host metadata, cache directory, `InstallDownloadedUpdate()`, and
  `OpenExternalUrl()` (`../foundation/system.h`)
- `updater_ui_backend_<os>.*` — implements `GetUiBackend()` (`../foundation/updater_ui_backend.h`)
- `updater_ui_preferences_<os>.*` — implements `GetUiPreferencesStore()` and `UiPreferredLanguages()` (`../foundation/updater_ui_preferences.h`)

Partial implementations are supported: for example, a mobile platform can provide `http_<os>`
and `system_<os>` with `SystemSupportsCheck() == true` and `OpenExternalUrl()` while leaving
download, install, and `UpdaterUI` at their defaults.
