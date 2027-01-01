# `dazzle-updater` Release CLI

`dazzle-updater` is the production cross-platform CLI for Ed25519 package signing,
`schema: 1` release index generation and multi-platform merging, and pre-publish
preflight checks using the exact same `dazzle_updater::ParseReleaseIndex` selector
and Monocypher Ed25519 implementation embedded in the client library.

It is headless (zero UI or HTTP framework dependencies) and builds on macOS, Linux,
and Windows. Existing `fixture_signer` remains in `core/tests/` strictly for local
test fixtures.

## Build

`DAZZLE_BUILD_CLI` is `ON` by default (automatically disabled when `DAZZLE_STORE_ONLY=ON`):

```sh
cmake -S core -B core/build
cmake --build core/build --target dazzle_updater_cli --parallel
./core/build/tools/cli/dazzle-updater --help
```

To omit the CLI when embedding `core/` as a library only:

```sh
cmake -S core -B core/build -DDAZZLE_BUILD_CLI=OFF
```

## Security & CI Key Injection

- **CSPRNG**: `keygen` reads 32 random bytes from `/dev/urandom` on POSIX and
  `BCryptGenRandom` on Windows.
- **Safe key files**: `keygen --private-key-out <path>` creates the key file with
  `0600` permissions on POSIX (`O_NOFOLLOW` + `fchmod(0600)`), refuses to overwrite
  an existing file unless `--force` is passed, and **never prints the private key**
  to stdout or stderr.
- **No secret CLI arguments**: Passing `--private-key`, `--secret-key`, or `--key`
  on the command line is rejected so secrets cannot leak into process listings or
  CI logs. Error messages never echo private key material, and sensitive buffers are
  wiped with `crypto_wipe()`.
- **Supported private key formats**: Base64-encoded 64-byte Ed25519 secret key
  (`seed || public_key`, matching Monocypher/libsodium) or 32-byte raw RFC 8032
  Ed25519 seed (compatible with Sparkle keys).
- **Non-interactive injection sources** (for `pubkey`, `sign`, and `index add --sign`):
  1. `DAZZLE_UPDATER_PRIVATE_KEY` environment variable (default)
  2. `--key-env <VAR>` custom environment variable
  3. `--key-file <PATH>` path to a secret file (e.g. mounted CI secret)
  4. `--key-stdin` piped on stdin

## Commands

### `keygen` — Generate an Ed25519 key pair

```sh
dazzle-updater keygen \
  --private-key-out ./release-signing.key \
  --public-key-out ./release-signing.pub
```

Prints only the Base64 public key to stdout (or JSON with `--json`). Store the
contents of `release-signing.key` in your CI secret manager (`DAZZLE_UPDATER_PRIVATE_KEY`)
and embed the public key in your application via `Updater::SetPublicKey()`.

### `pubkey` — Export Base64 public key

```sh
dazzle-updater pubkey                                 # reads DAZZLE_UPDATER_PRIVATE_KEY
dazzle-updater pubkey --key-file ./release-signing.key
dazzle-updater pubkey --key-stdin < ./release-signing.key
```

### `sign` and `verify` — Streaming package signing & verification

Signing streams packages in 64 KiB chunks (O(1) RAM) so multi-hundred-MB installers
can be signed safely in memory-constrained CI runners:

```sh
SIG=$(dazzle-updater sign dist/MyApp-2.0.0-macos.zip)
dazzle-updater verify dist/MyApp-2.0.0-macos.zip \
  --public-key "$(cat release-signing.pub)" \
  --signature "$SIG"
```

`verify` exits `0` on match and non-zero on mismatch or invalid key/signature.

### `index init` / `index add` / `index merge`

Create an empty schema 1 index:

```sh
dazzle-updater index init --out releases.json --channel stable
```

Emit a per-platform fragment during parallel builds (auto-computes `size` and signs
the local package when `--file` and `--sign` are given):

```sh
dazzle-updater index add \
  --out macos-fragment.json \
  --version 2.0.0 \
  --display-version 2.0 \
  --channel stable \
  --date 2026-10-01T00:00:00Z \
  --release-notes-file CHANGELOG-2.0.0.md \
  --platform macos --arch universal --format zip \
  --min-os 12.0 \
  --url https://cdn.example.com/releases/2.0.0/MyApp-2.0.0-macos.zip \
  --file dist/MyApp-2.0.0-macos.zip \
  --sign
```

Merge parallel platform fragments together with an existing `releases.json` (to keep
older releases available for legacy clients):

```sh
dazzle-updater index merge \
  --out releases.staged.json \
  existing-releases.json \
  macos-fragment.json \
  windows-fragment.json \
  linux-fragment.json
```

`index add` and `index merge` reject duplicate `(platform, arch)` targets within a
release (unless `--replace-asset` / `--allow-replace` is explicitly passed) and
reject prerelease versions (e.g. `2.0.0-beta.1`) in the `stable` channel.

### `index validate` and `preflight`

`preflight` validates schema 1 structure, channel isolation, signature syntax,
format/platform compatibility, duplicate `(platform, arch)` targets, optional local
asset sizes and Ed25519 signatures, and dry-runs client selection using the real
`dazzle_updater::ParseReleaseIndex` implementation across every expected target:

```sh
dazzle-updater preflight releases.staged.json \
  --public-key-file release-signing.pub \
  --assets-dir dist/ \
  --verify-version 2.0.0 \
  --only-channel stable \
  --require-https \
  --current-version 1.9.0 \
  --expect-desktop \
  --expect-version 2.0.0
```

Target syntax for `--expect`:

```
<platform>/<arch>[@<system_version>][:<channel>[:<distribution>]]
```

Examples:
- `--expect macos/arm64,macos/x64,windows/x64,linux/x64` (equivalent to `--expect-desktop`)
- `--expect macos/arm64@13.0` (verify `minimumSystemVersion` does not exclude macOS 13 clients)
- `--expect macos/arm64:beta` (verify `beta` channel selection)

`preflight` exits non-zero if:
- any release has duplicate `(platform, arch)` targets (including omitted `arch` colliding with `universal`),
- any asset has a missing, malformed, all-zero, or cryptographically mismatched signature,
- any prerelease version (`-beta`, `-rc`, `-alpha`, `-dev`) leaks into `stable`,
- any release falls outside `--only-channel`, or
- any expected platform/arch target fails to select an installable package or hits `unsupported-format`.

## Publish Ordering Rule (Immutable Assets First)

Always publish in two phases so clients never observe a `releases.json` pointing at
missing or half-uploaded packages:

1. **Upload immutable, versioned package files first** (e.g. `/releases/2.0.0/MyApp-2.0.0-*.{zip,exe}`) with long cache TTL (`Cache-Control: public, max-age=31536000, immutable`).
2. **Run `dazzle-updater preflight`** against the staged `releases.json` and local package files.
3. **Publish `releases.json` last** (atomic replacement, short cache TTL such as `Cache-Control: public, max-age=60`).

## Example 1: Standalone GitHub Actions Workflow

```yaml
name: Release

on:
  push:
    tags: ["v*"]

jobs:
  build-platform:
    strategy:
      fail-fast: true
      matrix:
        include:
          - os: macos-14
            platform: macos
            arch: universal
            format: zip
            min_os: "12.0"
            installer_args: ""
            artifact_name: MyApp-${{ github.ref_name }}-macos.zip
          - os: windows-latest
            platform: windows
            arch: x64
            format: exe
            min_os: "10.0.17763"
            installer_args: "/SILENT"
            artifact_name: MyApp-${{ github.ref_name }}-win-x64.exe
          - os: ubuntu-22.04
            platform: linux
            arch: x64
            format: zip
            min_os: ""
            installer_args: ""
            artifact_name: MyApp-${{ github.ref_name }}-linux-x64.zip
    runs-on: ${{ matrix.os }}
    steps:
      - uses: actions/checkout@v4

      - name: Build dazzle-updater CLI
        run: |
          cmake -S core -B core/build -DBUILD_TESTING=OFF
          cmake --build core/build --target dazzle_updater_cli --config Release --parallel

      - name: Build application package
        run: |
          # Replace with your app build producing dist/${{ matrix.artifact_name }}
          mkdir -p dist

      - name: Sign package and emit platform index fragment
        shell: bash
        env:
          DAZZLE_UPDATER_PRIVATE_KEY: ${{ secrets.DAZZLE_UPDATER_PRIVATE_KEY }}
          VERSION: ${{ github.ref_name }}
        run: |
          VER="${VERSION#v}"
          CLI="core/build/tools/cli/dazzle-updater"
          [ -f "core/build/tools/cli/Release/dazzle-updater.exe" ] && CLI="core/build/tools/cli/Release/dazzle-updater.exe"
          ARGS=(
            index add
            --out "fragment-${{ matrix.platform }}-${{ matrix.arch }}.json"
            --version "$VER"
            --channel stable
            --date "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
            --platform "${{ matrix.platform }}"
            --arch "${{ matrix.arch }}"
            --format "${{ matrix.format }}"
            --url "https://updates.example.com/releases/${VER}/${{ matrix.artifact_name }}"
            --file "dist/${{ matrix.artifact_name }}"
            --sign
          )
          [ -n "${{ matrix.min_os }}" ] && ARGS+=(--min-os "${{ matrix.min_os }}")
          [ -n "${{ matrix.installer_args }}" ] && ARGS+=(--installer-arguments "${{ matrix.installer_args }}")
          "$CLI" "${ARGS[@]}"

      - uses: actions/upload-artifact@v4
        with:
          name: release-${{ matrix.platform }}-${{ matrix.arch }}
          path: |
            dist/${{ matrix.artifact_name }}
            fragment-${{ matrix.platform }}-${{ matrix.arch }}.json

  publish:
    needs: build-platform
    runs-on: ubuntu-22.04
    steps:
      - uses: actions/checkout@v4

      - uses: actions/download-artifact@v4
        with:
          path: artifacts
          merge-multiple: true

      - name: Build dazzle-updater CLI
        run: |
          cmake -S core -B core/build -DBUILD_TESTING=OFF
          cmake --build core/build --target dazzle_updater_cli --parallel

      - name: Merge parallel fragments with existing releases.json
        env:
          VERSION: ${{ github.ref_name }}
        run: |
          VER="${VERSION#v}"
          mkdir -p staged/releases/"$VER"
          cp artifacts/dist/* staged/releases/"$VER"/

          # Optionally pull existing releases.json so older clients keep upgrade history
          curl -fsSL https://updates.example.com/releases.json -o existing-releases.json \
            || ./core/build/tools/cli/dazzle-updater index init --out existing-releases.json --channel stable

          ./core/build/tools/cli/dazzle-updater index merge \
            --out releases.staged.json \
            existing-releases.json \
            artifacts/fragment-*.json

      - name: Preflight (schema, Ed25519 signatures, and real ParseReleaseIndex dry-run)
        env:
          VERSION: ${{ github.ref_name }}
          DAZZLE_UPDATER_PUBLIC_KEY: ${{ vars.DAZZLE_UPDATER_PUBLIC_KEY }}
        run: |
          VER="${VERSION#v}"
          ./core/build/tools/cli/dazzle-updater preflight releases.staged.json \
            --public-key "$DAZZLE_UPDATER_PUBLIC_KEY" \
            --assets-dir staged \
            --verify-version "$VER" \
            --only-channel stable \
            --require-https \
            --current-version 1.0.0 \
            --expect-desktop \
            --expect-version "$VER"

      - name: 1. Upload immutable versioned assets first
        env:
          VERSION: ${{ github.ref_name }}
        run: |
          VER="${VERSION#v}"
          aws s3 sync "staged/releases/${VER}/" "s3://updates-bucket/releases/${VER}/" \
            --cache-control "public, max-age=31536000, immutable"

      - name: 2. Publish releases.json last
        run: |
          aws s3 cp releases.staged.json s3://updates-bucket/releases.json \
            --content-type application/json \
            --cache-control "public, max-age=60"
```

## Example 2: Consuming Fastforge Outputs

[Fastforge](https://fastforge.dev) packages Flutter desktop apps into
`dist/<version>/` (for example `zip` on macOS/Linux and `exe` via Inno Setup on
Windows). After running `fastforge release` on each platform runner (or downloading
Fastforge's artifacts into `dist/<version>/`), wrap the artifacts with
`dazzle-updater`:

```sh
#!/usr/bin/env bash
set -euo pipefail

VERSION="2.0.0"
CDN_BASE="https://updates.example.com/releases/${VERSION}"
DIST_DIR="dist/${VERSION}"
CLI="./core/build/tools/cli/dazzle-updater"

# Prerequisite: DAZZLE_UPDATER_PRIVATE_KEY is injected by CI secret storage
# and DAZZLE_UPDATER_PUBLIC_KEY holds the matching Base64 public key.
: "${DAZZLE_UPDATER_PRIVATE_KEY:?set DAZZLE_UPDATER_PRIVATE_KEY}"
: "${DAZZLE_UPDATER_PUBLIC_KEY:?set DAZZLE_UPDATER_PUBLIC_KEY}"

# 1. Sign each Fastforge output and emit per-platform fragments
"$CLI" index add \
  --out build/frag-macos.json \
  --version "$VERSION" \
  --channel stable \
  --platform macos --arch universal --format zip \
  --min-os 12.0 \
  --url "${CDN_BASE}/my_app-${VERSION}-macos.zip" \
  --file "${DIST_DIR}/my_app-${VERSION}-macos.zip" \
  --sign

"$CLI" index add \
  --out build/frag-windows.json \
  --version "$VERSION" \
  --channel stable \
  --platform windows --arch x64 --format exe \
  --min-os 10.0.17763 \
  --installer-arguments "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART" \
  --url "${CDN_BASE}/my_app-${VERSION}-windows-setup.exe" \
  --file "${DIST_DIR}/my_app-${VERSION}-windows-setup.exe" \
  --sign

"$CLI" index add \
  --out build/frag-linux.json \
  --version "$VERSION" \
  --channel stable \
  --platform linux --arch x64 --format zip \
  --url "${CDN_BASE}/my_app-${VERSION}-linux.zip" \
  --file "${DIST_DIR}/my_app-${VERSION}-linux.zip" \
  --sign

# 2. Merge fragments (optionally including existing-releases.json)
"$CLI" index merge \
  --out build/releases.json \
  build/frag-macos.json \
  build/frag-windows.json \
  build/frag-linux.json

# 3. Preflight before uploading anything
"$CLI" preflight build/releases.json \
  --public-key "$DAZZLE_UPDATER_PUBLIC_KEY" \
  --assets-dir "$DIST_DIR" \
  --verify-version "$VERSION" \
  --only-channel stable \
  --require-https \
  --current-version 1.0.0 \
  --expect-desktop \
  --expect-version "$VERSION"

# 4. Upload immutable assets first, then publish releases.json last
aws s3 sync "$DIST_DIR/" "s3://updates-bucket/releases/${VERSION}/" \
  --cache-control "public, max-age=31536000, immutable"
aws s3 cp build/releases.json "s3://updates-bucket/releases.json" \
  --content-type application/json \
  --cache-control "public, max-age=60"
```

## Local Static Server Verification with `updater_example`

You can verify a staged directory locally end-to-end before pushing to your CDN:

```sh
# 1. Generate a disposable key pair
./core/build/tools/cli/dazzle-updater keygen \
  --private-key-out /tmp/dazzle-demo.key \
  --public-key-out /tmp/dazzle-demo.pub

# 2. Sign a package and create releases.json in /tmp/dazzle-www
mkdir -p /tmp/dazzle-www/packages
zip -q /tmp/dazzle-www/packages/MyApp-2.0.0.zip README.md

./core/build/tools/cli/dazzle-updater index add \
  --out /tmp/dazzle-www/releases.json \
  --version 2.0.0 --channel stable \
  --platform macos --arch arm64 --format zip \
  --url http://127.0.0.1:8787/packages/MyApp-2.0.0.zip \
  --file /tmp/dazzle-www/packages/MyApp-2.0.0.zip \
  --sign --key-file /tmp/dazzle-demo.key

# 3. Preflight locally
./core/build/tools/cli/dazzle-updater preflight /tmp/dazzle-www/releases.json \
  --public-key-file /tmp/dazzle-demo.pub \
  --assets-dir /tmp/dazzle-www \
  --only-channel stable \
  --current-version 1.0.0 \
  --expect macos/arm64 \
  --expect-version 2.0.0

# 4. Serve over static HTTP and run the real C++ client
python3 -m http.server 8787 --bind 127.0.0.1 --directory /tmp/dazzle-www &
SERVER_PID=$!
./core/build/examples/updater_example/updater_example \
  http://127.0.0.1:8787/releases.json \
  "$(cat /tmp/dazzle-demo.pub)" \
  1.0.0
kill "$SERVER_PID"
```
