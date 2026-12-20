# examples

Complete apps built with a UI framework on top of one of the bindings. Each directory is
named `<framework>_<module>_example`. The application name and build product use
`<Framework>UpdaterExample`, preserving the framework’s capitalization.

| Example | Framework | Binding | Platforms |
| --- | --- | --- | --- |
| [FlutterUpdaterExample](flutter_updater_example) | Flutter | [Dart](../bindings/dart) | macOS |
| [WinUI3UpdaterExample](winui3_updater_ui_example) | WinUI 3 (Windows App SDK) | [C#](../bindings/csharp) | Windows |
| [MyGoUpdaterExample](mygo_updater_example) | MyGo native UI | [Go](../bindings/go) | macOS verified; Linux/Windows need native dependencies |
| [SwiftUIUpdaterExample](swiftui_updater_example) | SwiftUI | [Swift](../bindings/swift) | macOS 13+ |

The minimal per-module programs live next to the code they exercise:
`core/examples/` (C++ and C) and each binding's own `example`/`examples` directory.
`core/examples/updater_ui_example` is the one that shows the built-in windows: `make demo`
starts a local signed feed and runs it on macOS, `make demo-linux` the same on Linux (see
[its README](../core/examples/updater_ui_example/README.md)).

These apps need their framework's SDK, so `make test` does not build them; `make flutter`
builds the Flutter one. The WinUI 3 example is built with `dotnet build` on Windows —
[its README](winui3_updater_ui_example/README.md) shows how to do that on a remote host.
`make mygo` builds the MyGo example; `make mygo-smoke` exercises its real window with
a local signed feed and exits without installing an update.
`make swiftui` builds the SwiftUI app bundle and tests its model. `make swiftui-demo`
opens native AppKit update windows with an installable update; `make swiftui-smoke`
verifies replacement and relaunch after you click through those windows.

For an offline tour of the native windows, run `make preview` on macOS or Linux,
or launch [WinUI3UpdaterExample](winui3_updater_ui_example) on Windows. Select
**UI Preview** (界面预览) in the host window. The three hosts share the same
[preview menu](../core/examples/updater_ui_example/README.md#offline-preview).

For repeatable manual cases, run `make test-server` and open the printed console URL.
The [shared test server](../tools/test_server/README.md) provides 21 scenarios including
no update, HTTP errors, slow downloads and cancellation, interrupted transfers, invalid
signatures and redirects. Copy its release URL and public key into any example.
`make demo` and `make demo-linux` use this server with an installable application;
set e.g. `SCENARIO=slow-download` to select the initial case, then switch cases in the console.
