#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "foundation/http.h"
#include "foundation/system.h"

// Internal per-application and per-asset cache management, cross-process locking, and
// pre-install verification for Updater. Not listed in API_HEADERS.

namespace dazzle_updater {

struct AssetCacheDescriptor {
  std::string app_identity;
  std::string install_target;
  std::string version;
  std::string channel;
  std::string distribution;
  std::string platform;
  std::string arch;
  std::string format;
  std::string download_url;
  std::string signature;
  std::string file_name;
};

struct AssetCachePaths {
  std::string app_dir;
  std::string app_lock_path;
  std::string assets_root;
  std::string asset_key;
  std::string asset_dir;
  std::string asset_lock_path;
  std::string package_path;
  std::string part_path;
  std::string metadata_path;
};

struct StagedUpdateRecord {
  std::string app_identity;
  std::string install_target;
  std::string version;
  std::string channel;
  std::string distribution;
  std::string format;
  std::string download_url;
  std::string signature;
  std::string public_key;
  std::string file_name;
  int64_t size = 0;
  std::string sha512;

  std::string package_path;
  std::string metadata_path;
  std::string asset_lock_path;
  std::string app_lock_path;
};

/// Resolves the current cache base directory, application identity, and install target
/// (honoring any test overrides installed via SetUpdateCacheOverridesForTesting()).
std::string CurrentCacheBaseDirectory();
std::string CurrentAppIdentity();
std::string CurrentInstallTarget();

/// Computes deterministic per-app and per-asset cache paths without touching the disk.
AssetCachePaths ComputeAssetCachePaths(const std::string& base_directory,
                                       const AssetCacheDescriptor& descriptor);

/// Creates the per-app and per-asset directories needed for locking and staging.
bool EnsureAssetCacheDirectories(const AssetCachePaths& paths, std::string* error);

/// Moves a verified `.part` file into `final_path` atomically, reusing `final_path` if it
/// already contains identical verified bytes.
bool StageVerifiedPartFile(const std::string& part_path, const std::string& final_path,
                           const std::string& expected_sha512, int64_t expected_size,
                           std::string* error);

/// Writes `staged.json` atomically beside the staged package.
bool WriteStagedUpdateMetadata(const StagedUpdateRecord& record, std::string* error);

/// Removes old asset directories under `app_dir/assets` whose `asset.lock` is not held by
/// any live process, and cleans leftover `.part`/`.tmp` files in `keep_asset_key`.
/// Caller must hold the app's exclusive `update.lock`.
void PruneUnusedAssets(const std::string& app_dir, const std::string& keep_asset_key);

/// Re-verifies target identity, install target, staged package presence, staged metadata,
/// file size/SHA-512 digest, and Ed25519 signature right before installer handoff.
/// On false, sets `error` and a stable `error_code` ("target-mismatch", "package-missing",
/// or "signature").
bool VerifyStagedUpdateForInstall(const StagedUpdateRecord& record,
                                  const std::string& current_public_key,
                                  const std::string& current_signature,
                                  const std::string& current_format,
                                  const std::string& current_version, std::string* error,
                                  std::string* error_code);

/// Downloads `url` to `destination_path` (using HttpClient by default, or test override).
HttpResult PerformPackageDownload(const std::string& url, const std::string& destination_path,
                                  const HttpProgress& progress);

/// Invokes the platform installer (using InstallDownloadedUpdate by default, or test override).
bool PerformPackageInstall(const std::string& downloaded_path, const std::string& format,
                           const std::string& installer_arguments, std::string* error,
                           std::string* error_code);

/// Test-only seams for deterministic unit tests (cleared by passing an empty struct).
struct UpdateCacheOverrides {
  std::function<std::string()> base_directory;
  std::function<std::string()> app_identity;
  std::function<std::string()> install_target;
  std::function<HttpResult(const std::string& url, const std::string& destination_path,
                           const HttpProgress& progress)>
      download;
  std::function<bool(const std::string& downloaded_path, const std::string& format,
                     const std::string& installer_arguments, std::string* error,
                     std::string* error_code)>
      install;
};

void SetUpdateCacheOverridesForTesting(UpdateCacheOverrides overrides);

}  // namespace dazzle_updater
