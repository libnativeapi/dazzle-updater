# dazzle updater

A cross-platform software update framework. dazzle updater has its own API: the default source
reads dazzle updater's own [release index](specs/release-index.md), and an optional `AppcastSource`
will read [Sparkle](https://sparkle-project.org) appcasts. This
workspace holds the C++ core library, its language bindings and the design specs together.
The C++ namespace, native library and Rust/Dart packages are named `dazzle_updater`;
the C ABI uses the `dazzle_` prefix, the C# package and namespace are `DazzleUpdater`,
the Swift module is `DazzleUpdater`, and the Go package is `dazzleupdater`.

| Directory | Contents |
| --- | --- |
| [core/](core) | The C++17 core library, C ABI, and [release CLI](core/tools/cli/README.md) — see [core/README.md](core/README.md) |
| [bindings/](bindings) | Language bindings: Rust, Dart, C#, Go, Swift |
| [examples/](examples) | Complete apps on a UI framework (Flutter, WinUI 3, MyGo, SwiftUI) |
| [specs/](specs) | Design rules for `core/` |

```bash
make test
```

Run `make test-server` for a local signed release server with a browser console and
21 success/failure scenarios that every example can use. `make demo` (macOS) and
`make demo-linux` include an actual application update and restart.
See [the test server guide](tools/test_server/README.md) for setup and cases;
`make test-server-test` verifies them against the real core.
