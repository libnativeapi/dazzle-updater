#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
xcrun clang++ -std=c++17 -c Tests/AppleStore/evidence.cpp -o "$tmp/evidence.o"
xcrun swiftc -I Sources/CDazzleUpdater -import-objc-header Tests/AppleStore/fixture.h \
    Sources/DazzleUpdater/*.swift Tests/AppleStore/main.swift "$tmp/evidence.o" "$1" \
    -lc++ -framework CoreServices -framework AppKit -framework Security -o "$tmp/test"
python3 ../../core/tests/macos_store_server.py "$tmp/test" --auto
