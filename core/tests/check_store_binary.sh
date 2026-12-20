#!/bin/sh
# Run on the unstripped archive or dylib before packaging. Public ABI stubs are expected.
set -eu
symbols=$(nm "$1")
strings=$(strings "$1")
for api in check_for_updates download_update install_update open_update_store; do
    printf '%s\n' "$symbols" | grep -q " T _dazzle_updater_${api}$" || {
        echo "Missing updater ABI entry: $api" >&2
        exit 1
    }
done
if printf '%s\n' "$symbols" | grep -E 'PerformPackage(Download|Install)|InstallDownloadedUpdate|StartInstallHelper|VerifyStagedUpdate|ComputeAssetCachePaths|VerifyFileSignature|NSTask| U _(posix_spawn|system|execve|write|open|unlink|ftruncate|flock)$'; then
    echo "Standalone code found in $1" >&2
    exit 1
fi
if printf '%s\n' "$strings" | grep -E 'install\.sh|/usr/bin/ditto|/bin/sh|dazzle_updater-old'; then
    echo "Installer helper found in $1" >&2
    exit 1
fi
