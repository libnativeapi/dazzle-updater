#!/bin/sh
# End-to-end install test on macOS.
#
# It builds throwaway application bundles around the updater example, serves a release
# index over HTTP, checks that a wrong public key is rejected, and verifies:
# 1. Normal replacement: 1.0.0 installs signed 2.0.0, next launch reports "confirmed",
#    and the subsequent launch reports "none".
# 2. Handoff failure: read-only parent directory fails with "permission", next launch
#    reports "handoff-failed" with error code "permission", and the subsequent launch
#    reports "none".
# 3. Old-version relaunch: pending handoff to 2.0.0 where the relaunched bundle is still
#    1.0.0 reports "unknown" (never "confirmed"), and the subsequent launch reports "none".
#
# Usage: macos_install_e2e.sh <path to updater_example> <path to fixture_signer>
set -eu

example="${1:?usage: macos_install_e2e.sh <updater_example> <fixture_signer>}"
signer="${2:?usage: macos_install_e2e.sh <updater_example> <fixture_signer>}"

bundle_id="com.example.dazzle_updater-e2e"
bundle_id_fail="com.example.dazzle_updater-e2e-fail"
bundle_id_old="com.example.dazzle_updater-e2e-old"
work="$(mktemp -d "${TMPDIR:-/tmp}/dazzle_updater-e2e.XXXXXX")"
server_pid=""
cleanup() {
  if [ -n "$server_pid" ]; then
    kill "$server_pid" 2>/dev/null || true
  fi
  chmod -R u+w "$work" 2>/dev/null || true
  rm -rf "$work"
  rm -rf "$HOME/Library/Caches/$bundle_id" \
         "$HOME/Library/Caches/$bundle_id_fail" \
         "$HOME/Library/Caches/$bundle_id_old"
}
trap cleanup EXIT INT TERM

# Start from a clean per-bundle cache in case an earlier aborted run left anything behind.
rm -rf "$HOME/Library/Caches/$bundle_id" \
       "$HOME/Library/Caches/$bundle_id_fail" \
       "$HOME/Library/Caches/$bundle_id_old"

fail() {
  echo "FAIL: $1" >&2
  exit 1
}

# make_bundle <path> <version> [<bundle_id>]
make_bundle() {
  id="${3:-$bundle_id}"
  mkdir -p "$1/Contents/MacOS"
  cp "$example" "$1/Contents/MacOS/dazzle_updater-e2e"
  cat > "$1/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleIdentifier</key><string>$id</string>
  <key>CFBundleName</key><string>DazzleUpdaterE2E</string>
  <key>CFBundleExecutable</key><string>dazzle_updater-e2e</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$2</string>
  <key>CFBundleVersion</key><string>$2</string>
</dict>
</plist>
PLIST
}

# Bundles for normal replacement (1.0.0 -> 2.0.0).
make_bundle "$work/DazzleUpdaterE2E.app" "1.0.0" "$bundle_id"
make_bundle "$work/staging/DazzleUpdaterE2E.app" "2.0.0" "$bundle_id"
echo "shipped in 2.0.0" > "$work/staging/DazzleUpdaterE2E.app/Contents/version-marker"

# Bundles for handoff failure (read-only parent directory).
mkdir -p "$work/readonly-parent"
make_bundle "$work/readonly-parent/DazzleUpdaterE2E.app" "1.0.0" "$bundle_id_fail"

# Bundles for old-version relaunch (advertises 2.0.0 but shipped bundle stays 1.0.0).
mkdir -p "$work/old-relaunch"
make_bundle "$work/old-relaunch/DazzleUpdaterE2E.app" "1.0.0" "$bundle_id_old"
make_bundle "$work/staging-old/DazzleUpdaterE2E.app" "1.0.0" "$bundle_id_old"
echo "still 1.0.0" > "$work/staging-old/DazzleUpdaterE2E.app/Contents/version-marker"

# Package both archives the way releases ship them.
ditto -c -k --sequesterRsrc --keepParent "$work/staging/DazzleUpdaterE2E.app" "$work/DazzleUpdaterE2E-2.0.0.zip"
ditto -c -k --sequesterRsrc --keepParent "$work/staging-old/DazzleUpdaterE2E.app" "$work/DazzleUpdaterE2E-unchanged.zip"

key_output="$("$signer" gen-key)"
public_key="$(printf '%s\n' "$key_output" | sed -n 's/^public //p')"
secret_key="$(printf '%s\n' "$key_output" | sed -n 's/^secret //p')"
other_public_key="$("$signer" gen-key | sed -n 's/^public //p')"
[ -n "$public_key" ] || fail "the fixture signer produced no public key"
[ -n "$secret_key" ] || fail "the fixture signer produced no secret key"

signature="$("$signer" sign "$secret_key" "$work/DazzleUpdaterE2E-2.0.0.zip")"
[ -n "$signature" ] || fail "the fixture signer produced no signature"
size="$(wc -c < "$work/DazzleUpdaterE2E-2.0.0.zip" | tr -d ' ')"

signature_old="$("$signer" sign "$secret_key" "$work/DazzleUpdaterE2E-unchanged.zip")"
[ -n "$signature_old" ] || fail "the fixture signer produced no signature for unchanged bundle"
size_old="$(wc -c < "$work/DazzleUpdaterE2E-unchanged.zip" | tr -d ' ')"

arch="$(uname -m | sed 's/x86_64/x64/')"

port="$(python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1]); s.close()')"

cat > "$work/releases.json" <<JSON
{
  "schema": 1,
  "releases": [
    {
      "version": "2.0.0",
      "displayVersion": "2.0",
      "releaseNotes": "## End to end",
      "assets": [
        {
          "platform": "macos",
          "arch": "$arch",
          "url": "http://127.0.0.1:$port/DazzleUpdaterE2E-2.0.0.zip",
          "size": $size,
          "format": "zip",
          "signature": "$signature"
        }
      ]
    }
  ]
}
JSON

cat > "$work/releases-old.json" <<JSON
{
  "schema": 1,
  "releases": [
    {
      "version": "2.0.0",
      "displayVersion": "2.0",
      "releaseNotes": "## Old version relaunch",
      "assets": [
        {
          "platform": "macos",
          "arch": "$arch",
          "url": "http://127.0.0.1:$port/DazzleUpdaterE2E-unchanged.zip",
          "size": $size_old,
          "format": "zip",
          "signature": "$signature_old"
        }
      ]
    }
  ]
}
JSON

(cd "$work" && exec python3 -m http.server "$port" --bind 127.0.0.1) > "$work/server.log" 2>&1 &
server_pid=$!
ready=""
for _ in $(seq 1 50); do
  if curl -fsS "http://127.0.0.1:$port/releases.json" > /dev/null 2>&1; then
    ready=yes
    break
  fi
  sleep 0.1
done
[ -n "$ready" ] || fail "the local release index server did not start"

run_app() {
  # $1 = app path, $2 = index filename, $3 = public key
  "$1/Contents/MacOS/dazzle_updater-e2e" \
    "http://127.0.0.1:$port/$2" "$3" "" --install 2>&1
}

verify_app() {
  # $1 = app path
  "$1/Contents/MacOS/dazzle_updater-e2e" --verify-last-install 2>&1
}

# 0. The bundle's own CFBundleShortVersionString is the current version: wrong key fails.
if wrong_output="$(run_app "$work/DazzleUpdaterE2E.app" "releases.json" "$other_public_key")"; then
  printf '%s\n' "$wrong_output"
  fail "a package signed by another key was accepted"
fi
printf '%s\n' "$wrong_output" | grep -q "signature" || {
  printf '%s\n' "$wrong_output"
  fail "the wrong key did not fail with the signature error code"
}

# 1. Normal replacement: 1.0.0 -> 2.0.0, verified as "confirmed", then "none".
if ! output="$(run_app "$work/DazzleUpdaterE2E.app" "releases.json" "$public_key")"; then
  printf '%s\n' "$output"
  fail "the update run failed"
fi
printf '%s\n' "$output"
printf '%s\n' "$output" | grep -q "update:          2.0" || fail "the update was not reported"
printf '%s\n' "$output" | grep -q "downloaded and signature verified" ||
  fail "the download was not verified"
printf '%s\n' "$output" | grep -q "installer started" || fail "the installer was not started"

# The helper waits for the process to exit, replaces the bundle, and relaunches it with no args.
installed=""
for _ in $(seq 1 150); do
  if [ -f "$work/DazzleUpdaterE2E.app/Contents/version-marker" ]; then
    installed=yes
    break
  fi
  sleep 0.2
done
[ -n "$installed" ] || fail "the application bundle was never replaced"

version="$(plutil -extract CFBundleShortVersionString raw -o - "$work/DazzleUpdaterE2E.app/Contents/Info.plist")"
[ "$version" = "2.0.0" ] || fail "the installed bundle reports version $version"

verify_confirmed="$(verify_app "$work/DazzleUpdaterE2E.app")"
printf '%s\n' "$verify_confirmed"
printf '%s\n' "$verify_confirmed" | grep -q "last install status:  confirmed" ||
  fail "expected confirmed status after normal replacement"
printf '%s\n' "$verify_confirmed" | grep -q "last install from:    1.0.0" ||
  fail "expected from version 1.0.0 after normal replacement"
printf '%s\n' "$verify_confirmed" | grep -q "last install target:  2.0.0" ||
  fail "expected target version 2.0.0 after normal replacement"

verify_after_confirmed="$(verify_app "$work/DazzleUpdaterE2E.app")"
printf '%s\n' "$verify_after_confirmed" | grep -q "last install status:  none" || {
  printf '%s\n' "$verify_after_confirmed"
  fail "expected none status on subsequent launch after confirmation"
}

# 2. Handoff failure: read-only parent directory -> "handoff-failed", then "none".
chmod 555 "$work/readonly-parent"
if fail_output="$(run_app "$work/readonly-parent/DazzleUpdaterE2E.app" "releases.json" "$public_key")"; then
  chmod 755 "$work/readonly-parent"
  printf '%s\n' "$fail_output"
  fail "install into a read-only parent directory unexpectedly succeeded"
fi
chmod 755 "$work/readonly-parent"
printf '%s\n' "$fail_output" | grep -q "install failed: permission:" || {
  printf '%s\n' "$fail_output"
  fail "handoff failure did not report permission error"
}

verify_failed="$(verify_app "$work/readonly-parent/DazzleUpdaterE2E.app")"
printf '%s\n' "$verify_failed"
printf '%s\n' "$verify_failed" | grep -q "last install status:  handoff-failed" ||
  fail "expected handoff-failed status after failed handoff"
printf '%s\n' "$verify_failed" | grep -q "last install from:    1.0.0" ||
  fail "expected from version 1.0.0 after failed handoff"
printf '%s\n' "$verify_failed" | grep -q "last install target:  2.0.0" ||
  fail "expected target version 2.0.0 after failed handoff"
printf '%s\n' "$verify_failed" | grep -q "last install error:   permission:" ||
  fail "expected permission error code after failed handoff"

verify_after_failed="$(verify_app "$work/readonly-parent/DazzleUpdaterE2E.app")"
printf '%s\n' "$verify_after_failed" | grep -q "last install status:  none" || {
  printf '%s\n' "$verify_after_failed"
  fail "expected none status on subsequent launch after handoff failure"
}

# 3. Old-version relaunch: pending handoff to 2.0.0 but 1.0.0 relaunches -> "unknown", then "none".
if ! old_output="$(run_app "$work/old-relaunch/DazzleUpdaterE2E.app" "releases-old.json" "$public_key")"; then
  printf '%s\n' "$old_output"
  fail "the old-relaunch handoff run failed"
fi
printf '%s\n' "$old_output" | grep -q "installer started" ||
  fail "the old-relaunch installer was not started"

replaced_old=""
for _ in $(seq 1 150); do
  if [ -f "$work/old-relaunch/DazzleUpdaterE2E.app/Contents/version-marker" ]; then
    replaced_old=yes
    break
  fi
  sleep 0.2
done
[ -n "$replaced_old" ] || fail "the old-relaunch helper never finished"

old_version="$(plutil -extract CFBundleShortVersionString raw -o - "$work/old-relaunch/DazzleUpdaterE2E.app/Contents/Info.plist")"
[ "$old_version" = "1.0.0" ] || fail "expected old-relaunch bundle to remain 1.0.0, got $old_version"

verify_unknown="$(verify_app "$work/old-relaunch/DazzleUpdaterE2E.app")"
printf '%s\n' "$verify_unknown"
printf '%s\n' "$verify_unknown" | grep -q "last install status:  unknown" ||
  fail "expected unknown status when old version relaunched"
printf '%s\n' "$verify_unknown" | grep -q "last install from:    1.0.0" ||
  fail "expected from version 1.0.0 on old-version relaunch"
printf '%s\n' "$verify_unknown" | grep -q "last install target:  2.0.0" ||
  fail "expected target version 2.0.0 on old-version relaunch"

verify_after_unknown="$(verify_app "$work/old-relaunch/DazzleUpdaterE2E.app")"
printf '%s\n' "$verify_after_unknown" | grep -q "last install status:  none" || {
  printf '%s\n' "$verify_after_unknown"
  fail "expected none status on subsequent launch after unknown outcome"
}

echo "PASS: macOS E2E verified normal replacement (confirmed->none), handoff failure (handoff-failed->none), and old-version relaunch (unknown->none)"
