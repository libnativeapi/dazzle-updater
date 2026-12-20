# dazzle updater for Swift

Swift Package Manager bindings for [dazzle updater](../../README.md). The
`DazzleUpdater` module wraps the generated C ABI and exposes `Updater`,
`ReleaseIndexSource` and `UpdaterUI`.

## Requirements

- Swift 6.0+
- CMake 3.12+ and a C++17 toolchain
- A full repository checkout: the native build uses `../../core`
- Python 3.9+ for the loopback HTTP test fixture

The build helper targets the host OS and architecture: macOS 13+ or Linux. macOS
needs Xcode Command Line Tools. Linux uses libcurl for HTTP and optionally GTK 4
for built-in windows (for example, `pkg-config`, `libcurl4-openssl-dev` and
`libgtk-4-dev` on Debian/Ubuntu). Without libcurl the core builds, but update
checks return `"unsupported-platform"`. Windows, iOS and cross-compilation are
not configured by this package's build helper.

## Build and use locally

From the repository root:

```sh
make swift
```

Or from this directory:

```sh
./build-native.sh
swift test
swift run updater-example
```

`build-native.sh` builds the shared native library in `build/lib` using CMake.
Run it again after changing native sources. SwiftPM does not run CMake during
`swift build` or `swift test`. The Swift wrappers are generated separately by
the repository's `./codegen`.

To consume this package, build the native library in a full checkout, then add
a local package dependency to your application's `Package.swift`:

```swift
dependencies: [
    .package(path: "/path/to/dazzle-updater/bindings/swift"),
],
targets: [
    .executableTarget(
        name: "MyApp",
        dependencies: [.product(name: "DazzleUpdater", package: "swift")]
    ),
],
```

Set the consuming package's macOS minimum to 13 or later. In Xcode, add
`bindings/swift` as a local package and select the `DazzleUpdater` library product.
The native library must already be built for the application's architecture.

This is a local workspace package, not a standalone remote SwiftPM dependency:
the repository root has no `Package.swift`, and this subdirectory needs the
sibling core sources. Its linker search and runtime paths use SwiftPM
[`unsafeFlags`](https://docs.swift.org/package-manager/PackageDescription/PackageDescription.html),
which also restrict its use as a versioned dependency. Local path consumption
is covered by the development workflow.

```swift
import DazzleUpdater

ReleaseIndexSource.shared.url = "https://example.com/myapp/releases.json"
let updater = Updater.shared
updater.currentVersion = "1.4.0"
updater.publicKey = "11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo="

// Run blocking actions on a worker queue in a UI application.
if updater.checkForUpdates() {
    if updater.isUpdateAvailable {
        print("Update available:", updater.updateDisplayVersion ?? "")
    }
} else {
    print(updater.errorCode ?? "", updater.errorMessage ?? "")
}
```

The wrappers are stateless `Sendable` final classes, with one `shared` instance
per class. The core synchronizes native state. `checkForUpdates()`,
`downloadUpdate()` and `installUpdate()` are synchronous and block the calling
thread; dispatch them to a worker queue in a UI application. Their Boolean
results and `errorCode` / `errorMessage` preserve the core's API.

Strings use UTF-8. Empty/native NULL results become `nil`; setting a string
property to `nil` passes an empty string. Input strings stop at the first NUL.
Native results are copied and freed with `dazzle_free_c_str`. Installer sizes
use `Int64`, progress uses `Double`, and names use Swift casing (`url`,
`updateReleaseNotesURL`, `isUpdateAvailable`).

`UpdaterUI.shared` exposes the optional built-in windows. The application must
own the platform UI event loop: AppKit on macOS, or an initialized GTK 4 host
and its main loop on Linux. Follow the core's
[UpdaterUI requirements](../../specs/updater-ui.md). The binding does not create
an application or event loop.

To build without native windows:

```sh
./build-native.sh -DDAZZLE_WITH_UPDATER_UI=OFF
```

CMake retains the option; pass `-DDAZZLE_WITH_UPDATER_UI=ON` to enable it again.
The helper defaults the macOS deployment target to 13.0 to match `Package.swift`.

## Distributing an application

Development executables find the shared library in this checkout's `build/lib`.
Distribute the library with your executable and configure a runtime search path:

- **macOS:** embed and sign `libDazzleUpdater.dylib` in the app's
  `Contents/Frameworks`, and add `@executable_path/../Frameworks` to the app's
  Runpath Search Paths. Its install name is `@rpath/libDazzleUpdater.dylib`.
  For a command-line program, place it beside the executable and build with
  `swift build -c release -Xlinker -rpath -Xlinker @executable_path`.
- **Linux:** place `libDazzleUpdater.so` beside the executable and build with
  `swift build -c release -Xlinker -rpath -Xlinker '$ORIGIN'`. The destination
  also needs Swift's runtime and the system libraries linked by CMake,
  including libcurl and GTK 4 when enabled.

## Development

The [SwiftUI example](../../examples/swiftui_updater_example/README.md) demonstrates
the native UpdaterUI flow in a macOS SwiftUI host, including download cancellation,
signature verification, installation and relaunch. Run `make swiftui-demo` from the repository root.

`Sources/DazzleUpdater/Updater.swift`, `ReleaseIndexSource.swift` and
`UpdaterUI.swift` are generated from the C++ headers. Change the headers or
[Swift emitter](../../tools/codegen/emit_swift.py), then run `./codegen` at the
repository root. The package manifest, C module map and shim, string helper,
CMake project, build script, example and tests are hand-written.

Tests cover singleton configuration, UTF-8/NULL/NUL handling, concurrent callers,
action errors, in-memory UI settings, release metadata above 32 bits, a signed
download and rejection with the wrong key. HTTP tests use a local Python server
and RFC 8032 test vectors; they never install an update or open windows. Tests
requiring HTTP skip when the native core lacks an HTTP implementation.

## One macOS build for both Apple stores

Configure once before the first check. The UI performs verification on its worker.
The host chooses the release channel independently of the store.

```swift
import DazzleUpdater

ReleaseIndexSource.shared.url = "https://example.com/releases.json"
let updater = Updater.shared
updater.channel = "stable"
updater.distribution = "apple-auto"
updater.storeAppID = "6448123456"
updater.testFlightInviteCode = "AbCdEf12"

// After the host window appears
_ = UpdaterUI.shared.checkForUpdatesInBackground()
// In the Check for Updates button handler, call UpdaterUI.shared.checkForUpdates().
```

Read `updater.resolvedDistribution` without blocking. It is `nil` until verification
succeeds, then `"appstore"` or `"testflight"` even if the app is up to date.
For a changelog before the first check, use
`let store = await Task.detached { Updater.shared.resolveDistribution() }.value`.
Concurrent calls share verification. Success lasts for the process. Failure
makes no index request, shows an error for manual checks and is silent for
authorized background checks. The next attempt retries.

Xcode and ordinary sandbox builds lack an Apple store distribution signature.
Use explicit distributions for local previews. The
[Swift integration test](Tests/AppleStore/main.swift) substitutes signing evidence
only in the test executable. Run `make test` from the repository root on macOS.
Automatic resolution works with the full library and with the store build below.
TestFlight build comparison remains a separate setting.

## Sandboxed macOS store application

From this directory build and check the library **before** embedding it in a
Mac App Store or TestFlight target.

```sh
./build-native.sh -DDAZZLE_STORE_ONLY=ON
sh ../../core/tests/check_store_binary.sh build/lib/libDazzleUpdater.dylib
```

Use the local package and embedding steps above. Add
[StoreExample.swift](Examples/StoreExample/StoreExample.swift) as the app entry
point in a macOS 13+ SwiftUI target. Use the [example entitlements](Examples/StoreExample/StoreExample.entitlements)
for App Sandbox and outgoing connections. Supply these string values in the
host target's Info.plist. Replace the sample identifiers and URL with your own.

| Key | Automatic (default) | Explicit App Store | Explicit TestFlight |
| --- | --- | --- | --- |
| `StoreExampleDistribution` | `apple-auto` | `appstore` | `testflight` |
| `StoreExampleAppID` | `6448123456` | `6448123456` | `AbCdEf12` |
| `StoreExampleTestFlightCode` | `AbCdEf12` | unused | unused |

Set `StoreExampleIndex` to your release index URL. The optional
`StoreExampleChannel` defaults to `stable`.

The app asks for automatic check permission on first appearance. Its button
also checks manually. Both flows use the host's store target. The app requires
no installer key, helper or access to its parent directory. Check the **embedded**
library with the same script before stripping. A plain `./build-native.sh` or
`make swift` restores the full native build in the same output directory.

## TestFlight builds

For an index entry such as
`{"version":"1.0.0+26","distribution":"testflight","assets":[]}`,
pass the marketing version and build together. Call this from a running macOS app.

```swift
func configureTestFlight(index: String, publicLink: String) {
    let updater = Updater.shared
    ReleaseIndexSource.shared.url = index
    updater.distribution = "testflight"
    updater.storeURL = publicLink
    updater.isTestFlightBuildComparisonEnabled = true
    if let version = Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String,
       let build = Bundle.main.object(forInfoDictionaryKey: "CFBundleVersion") as? String {
        updater.currentVersion = "\(version)+\(build)"  // e.g. 1.0.0+25
    }
    _ = UpdaterUI.shared.checkForUpdatesInBackground()
}
```

Use `UpdaterUI.shared.checkForUpdates()` for a menu action. Both checks use the
same selection rules. Only the user's confirmation opens TestFlight. The flag
defaults to false and has no effect on any other distribution.

## License

MIT
