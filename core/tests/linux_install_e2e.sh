#!/bin/sh
# End-to-end install test on Linux.
#
# It builds throwaway application directories around the updater example, serves a release
# index over HTTP, checks that a wrong public key is rejected, and verifies:
# 1. Normal replacement: 1.0.0 installs signed 2.0.0, next launch reports "confirmed",
#    and the subsequent launch reports "none".
# 2. Handoff failure: fails before replacement, next launch reports "handoff-failed" with
#    its error code, and the subsequent launch reports "none".
# 3. Old-version relaunch: pending handoff to 2.0.0 where the relaunched directory is still
#    1.0.0 reports "unknown" (never "confirmed"), and the subsequent launch reports "none".
#
# Usage: linux_install_e2e.sh <path to updater_example> <path to fixture_signer>
set -eu

example="${1:?usage: linux_install_e2e.sh <updater_example> <fixture_signer>}"
signer="${2:?usage: linux_install_e2e.sh <updater_example> <fixture_signer>}"

work="$(mktemp -d "${TMPDIR:-/tmp}/dazzle_updater-e2e.XXXXXX")"
export XDG_CACHE_HOME="$work/xdg-cache"
server_pid=""
cleanup() {
  if [ -n "$server_pid" ]; then
    kill "$server_pid" 2>/dev/null || true
  fi
  chmod -R u+w "$work" 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT INT TERM

fail() {
  echo "FAIL: $1" >&2
  exit 1
}

# make_app <directory> <version> [<marker text>]. The executable sits directly in the
# application directory, which is the directory dazzle_updater replaces: it is the one holding
# the running executable.
make_app() {
  mkdir -p "$1"
  cp "$example" "$1/dazzle_updater-e2e"
  printf '%s\n' "$2" > "$1/version"
  if [ -n "${3:-}" ]; then
    printf '%s\n' "$3" > "$1/version-marker"
  fi
}

# 1. Normal replacement (1.0.0 -> 2.0.0).
make_app "$work/DazzleUpdaterE2E" "1.0.0"
make_app "$work/staging/DazzleUpdaterE2E" "2.0.0" "shipped in 2.0.0"

# 2. Handoff failure (read-only parent directory for non-root, or malformed package for root).
mkdir -p "$work/readonly-parent"
make_app "$work/readonly-parent/DazzleUpdaterE2E" "1.0.0"

# 3. Old-version relaunch (advertises 2.0.0 but shipped directory stays 1.0.0).
mkdir -p "$work/old-relaunch"
make_app "$work/old-relaunch/DazzleUpdaterE2E" "1.0.0"
make_app "$work/staging-old/DazzleUpdaterE2E" "1.0.0" "still 1.0.0"

# Package releases: one top-level directory, the application's own name.
(cd "$work/staging" && zip -q -r "$work/DazzleUpdaterE2E-2.0.0.zip" "DazzleUpdaterE2E")
(cd "$work/staging-old" && zip -q -r "$work/DazzleUpdaterE2E-unchanged.zip" "DazzleUpdaterE2E")

# Also prepare a signed archive with no executable inside for root-user handoff-failure fallback.
mkdir -p "$work/staging-bad/DazzleUpdaterE2E"
printf 'not executable\n' > "$work/staging-bad/DazzleUpdaterE2E/README.txt"
(cd "$work/staging-bad" && zip -q -r "$work/DazzleUpdaterE2E-bad.zip" "DazzleUpdaterE2E")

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
[ -n "$signature_old" ] || fail "the fixture signer produced no signature for unchanged archive"
size_old="$(wc -c < "$work/DazzleUpdaterE2E-unchanged.zip" | tr -d ' ')"

signature_bad="$("$signer" sign "$secret_key" "$work/DazzleUpdaterE2E-bad.zip")"
[ -n "$signature_bad" ] || fail "the fixture signer produced no signature for bad archive"
size_bad="$(wc -c < "$work/DazzleUpdaterE2E-bad.zip" | tr -d ' ')"

arch="$(uname -m | sed -e 's/x86_64/x64/' -e 's/aarch64/arm64/')"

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
          "platform": "linux",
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
          "platform": "linux",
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

cat > "$work/releases-bad.json" <<JSON
{
  "schema": 1,
  "releases": [
    {
      "version": "2.0.0",
      "displayVersion": "2.0",
      "releaseNotes": "## Bad archive",
      "assets": [
        {
          "platform": "linux",
          "arch": "$arch",
          "url": "http://127.0.0.1:$port/DazzleUpdaterE2E-bad.zip",
          "size": $size_bad,
          "format": "zip",
          "signature": "$signature_bad"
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
  # $1 = app directory, $2 = index filename, $3 = public key
  ver="$(cat "$1/version")"
  "$1/dazzle_updater-e2e" "http://127.0.0.1:$port/$2" "$3" "$ver" --install 2>&1
}

verify_app() {
  # $1 = app directory
  ver="$(cat "$1/version")"
  "$1/dazzle_updater-e2e" --verify-last-install --current-version "$ver" 2>&1
}

# 0. Wrong public key is rejected with signature error code.
if wrong_output="$(run_app "$work/DazzleUpdaterE2E" "releases.json" "$other_public_key")"; then
  printf '%s\n' "$wrong_output"
  fail "a package signed by another key was accepted"
fi
printf '%s\n' "$wrong_output" | grep -q "signature" || {
  printf '%s\n' "$wrong_output"
  fail "the wrong key did not fail with the signature error code"
}

# 1. Normal replacement: 1.0.0 -> 2.0.0, verified as "confirmed", then "none".
if ! output="$(run_app "$work/DazzleUpdaterE2E" "releases.json" "$public_key")"; then
  printf '%s\n' "$output"
  fail "the update run failed"
fi
printf '%s\n' "$output"
printf '%s\n' "$output" | grep -q "update:          2.0" || fail "the update was not reported"
printf '%s\n' "$output" | grep -q "downloaded and signature verified" ||
  fail "the download was not verified"
printf '%s\n' "$output" | grep -q "installer started" || fail "the installer was not started"

# The helper waits for the process to exit, replaces the directory, and starts it again with no args.
installed=""
for _ in $(seq 1 150); do
  if [ -f "$work/DazzleUpdaterE2E/version-marker" ]; then
    installed=yes
    break
  fi
  sleep 0.2
done
[ -n "$installed" ] || {
  printf '%s\n' "$output"
  fail "the application directory was not replaced"
}
[ -x "$work/DazzleUpdaterE2E/dazzle_updater-e2e" ] || fail "the replaced directory lost its executable"
[ "$(cat "$work/DazzleUpdaterE2E/version")" = "2.0.0" ] || fail "the replaced directory did not update to 2.0.0"

verify_confirmed="$(verify_app "$work/DazzleUpdaterE2E")"
printf '%s\n' "$verify_confirmed"
printf '%s\n' "$verify_confirmed" | grep -q "last install status:  confirmed" ||
  fail "expected confirmed status after normal replacement"
printf '%s\n' "$verify_confirmed" | grep -q "last install from:    1.0.0" ||
  fail "expected from version 1.0.0 after normal replacement"
printf '%s\n' "$verify_confirmed" | grep -q "last install target:  2.0.0" ||
  fail "expected target version 2.0.0 after normal replacement"

verify_after_confirmed="$(verify_app "$work/DazzleUpdaterE2E")"
printf '%s\n' "$verify_after_confirmed" | grep -q "last install status:  none" || {
  printf '%s\n' "$verify_after_confirmed"
  fail "expected none status on subsequent launch after confirmation"
}

# 2. Handoff failure -> "handoff-failed", then "none".
expected_fail_code="permission"
fail_index="releases.json"
if [ "$(id -u)" -ne 0 ]; then
  chmod 555 "$work/readonly-parent"
else
  expected_fail_code="installer"
  fail_index="releases-bad.json"
fi
if fail_output="$(run_app "$work/readonly-parent/DazzleUpdaterE2E" "$fail_index" "$public_key")"; then
  chmod 755 "$work/readonly-parent" 2>/dev/null || true
  printf '%s\n' "$fail_output"
  fail "expected handoff failure unexpectedly succeeded"
fi
chmod 755 "$work/readonly-parent" 2>/dev/null || true
printf '%s\n' "$fail_output" | grep -q "install failed: $expected_fail_code:" || {
  printf '%s\n' "$fail_output"
  fail "handoff failure did not report $expected_fail_code error"
}

verify_failed="$(verify_app "$work/readonly-parent/DazzleUpdaterE2E")"
printf '%s\n' "$verify_failed"
printf '%s\n' "$verify_failed" | grep -q "last install status:  handoff-failed" ||
  fail "expected handoff-failed status after failed handoff"
printf '%s\n' "$verify_failed" | grep -q "last install from:    1.0.0" ||
  fail "expected from version 1.0.0 after failed handoff"
printf '%s\n' "$verify_failed" | grep -q "last install target:  2.0.0" ||
  fail "expected target version 2.0.0 after failed handoff"
printf '%s\n' "$verify_failed" | grep -q "last install error:   $expected_fail_code:" ||
  fail "expected $expected_fail_code error code after failed handoff"

verify_after_failed="$(verify_app "$work/readonly-parent/DazzleUpdaterE2E")"
printf '%s\n' "$verify_after_failed" | grep -q "last install status:  none" || {
  printf '%s\n' "$verify_after_failed"
  fail "expected none status on subsequent launch after handoff failure"
}

# 3. Old-version relaunch: pending handoff to 2.0.0 but 1.0.0 relaunches -> "unknown", then "none".
if ! old_output="$(run_app "$work/old-relaunch/DazzleUpdaterE2E" "releases-old.json" "$public_key")"; then
  printf '%s\n' "$old_output"
  fail "the old-relaunch handoff run failed"
fi
printf '%s\n' "$old_output" | grep -q "installer started" ||
  fail "the old-relaunch installer was not started"

replaced_old=""
for _ in $(seq 1 150); do
  if [ -f "$work/old-relaunch/DazzleUpdaterE2E/version-marker" ]; then
    replaced_old=yes
    break
  fi
  sleep 0.2
done
[ -n "$replaced_old" ] || fail "the old-relaunch helper never finished"
[ "$(cat "$work/old-relaunch/DazzleUpdaterE2E/version")" = "1.0.0" ] ||
  fail "expected old-relaunch directory to remain 1.0.0"

verify_unknown="$(verify_app "$work/old-relaunch/DazzleUpdaterE2E")"
printf '%s\n' "$verify_unknown"
printf '%s\n' "$verify_unknown" | grep -q "last install status:  unknown" ||
  fail "expected unknown status when old version relaunched"
printf '%s\n' "$verify_unknown" | grep -q "last install from:    1.0.0" ||
  fail "expected from version 1.0.0 on old-version relaunch"
printf '%s\n' "$verify_unknown" | grep -q "last install target:  2.0.0" ||
  fail "expected target version 2.0.0 on old-version relaunch"

verify_after_unknown="$(verify_app "$work/old-relaunch/DazzleUpdaterE2E")"
printf '%s\n' "$verify_after_unknown" | grep -q "last install status:  none" || {
  printf '%s\n' "$verify_after_unknown"
  fail "expected none status on subsequent launch after unknown outcome"
}

echo "PASS: Linux E2E verified normal replacement (confirmed->none), handoff failure (handoff-failed->none), and old-version relaunch (unknown->none)"
