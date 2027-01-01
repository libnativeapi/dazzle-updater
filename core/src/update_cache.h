#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "foundation/http.h"
#include "foundation/system.h"

// Internal per-application and per-asset cache management, cross-process locking,
// resumable download metadata, disk-space pre-checks, and pre-install verification for
// Updater. Not listed in API_HEADERS.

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
  std::string part_meta_path;
  std::string metadata_path;
};

struct AppCachePaths {
  std::string app_dir;
  std::string app_lock_path;
  std::string install_handoff_path;
};

struct InstallHandoffRecord {
  std::string app_identity;
  std::string install_target;
  std::string from_version;
  std::string target_version;
  std::string format;
  std::string status;  // "pending" or "handoff-failed"
  std::string error_code;
  std::string error_message;
  int64_t updated_at_epoch_sec = 0;
};

struct PartialDownloadMetadata {
  std::string url;
  std::string signature;
  std::string etag;
  std::string last_modified;
  bool accept_ranges_bytes = false;
  int64_t total_size = 0;
  int64_t updated_at_epoch_sec = 0;
};

struct DownloadTransferStats {
  int64_t bytes_transferred = 0;
  int64_t file_size = 0;
  bool resumed = false;
  int attempts = 0;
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
  int64_t bytes_transferred = 0;
  bool resumed = false;
  int attempts = 0;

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

/// Current Unix epoch time in seconds (overridable for tests).
int64_t CurrentEpochSeconds();

/// Default bounded retry configuration (overridable for tests).
int EffectiveMaxDownloadRetries();
int EffectiveRetryBaseDelayMs();
int64_t EffectivePartialMaxAgeSeconds();

/// Computes deterministic per-app cache paths without touching the disk.
AppCachePaths ComputeAppCachePaths(const std::string& base_directory,
                                   const std::string& app_identity);

/// Computes deterministic per-app and per-asset cache paths without touching the disk.
AssetCachePaths ComputeAssetCachePaths(const std::string& base_directory,
                                       const AssetCacheDescriptor& descriptor);

/// Persists, loads, and removes the per-application install handoff record (`install_handoff.json`).
bool WriteInstallHandoffRecord(const std::string& path, const InstallHandoffRecord& record,
                               std::string* error);
bool ReadInstallHandoffRecord(const std::string& path, InstallHandoffRecord* out);
void RemoveInstallHandoffRecord(const std::string& path);

/// Clears Updater's in-memory install handoff state so tests can simulate a fresh process launch.
void ResetLastInstallStateForTesting();

/// Creates the per-app and per-asset directories needed for locking and staging.
bool EnsureAssetCacheDirectories(const AssetCachePaths& paths, std::string* error);

/// Partial download metadata helpers for Range/If-Range resumption.
bool ReadPartialDownloadMetadata(const std::string& meta_path, PartialDownloadMetadata* out);
bool WritePartialDownloadMetadata(const std::string& meta_path,
                                  const PartialDownloadMetadata& meta);
void RemovePartialDownloadFiles(const std::string& part_path, const std::string& meta_path);

/// Picks the strongest RFC 9110 `If-Range` validator (strong ETag preferred over Last-Modified),
/// or "" when the server provided no safe resume validator.
std::string SelectResumeValidator(const PartialDownloadMetadata& meta);

/// Checks whether a 206 response still matches the previously recorded resource validator
/// and total size.
bool DoesResponseMatchResumeValidator(const PartialDownloadMetadata& meta,
                                      const HttpResult& response);

/// Pre-checks available disk space in `directory` before downloading or resuming.
/// Sets `error` when insufficient space is available.
bool CheckDownloadDiskSpace(const std::string& directory, int64_t expected_total_bytes,
                            int64_t existing_part_bytes, std::string* error);

/// Cleans expired `.part`, `.part.meta`, and `.tmp` files across unlocked asset directories
/// under `app_dir/assets`, removing empty non-active directories (never removing
/// `keep_asset_key` itself). Caller must hold the app's exclusive `update.lock`.
void PruneExpiredPartialFiles(const std::string& app_dir, const std::string& keep_asset_key,
                              int64_t max_age_seconds);

/// Moves a verified `.part` file into `final_path` atomically, reusing `final_path` if it
/// already contains identical verified bytes.
bool StageVerifiedPartFile(const std::string& part_path, const std::string& final_path,
                           const std::string& expected_sha512, int64_t expected_size,
                           std::string* error);

/// Writes `staged.json` atomically beside the staged package.
bool WriteStagedUpdateMetadata(const StagedUpdateRecord& record, std::string* error);

/// Removes old asset directories under `app_dir/assets` whose `asset.lock` is not held by
/// any live process, and cleans leftover `.part`/`.part.meta`/`.tmp` files in `keep_asset_key`.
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
                                  const HttpProgress& progress,
                                  const HttpRequestOptions& options = HttpRequestOptions());

/// Invokes the platform installer (using InstallDownloadedUpdate by default, or test override).
bool PerformPackageInstall(const std::string& downloaded_path, const std::string& format,
                           const std::string& installer_arguments, std::string* error,
                           std::string* error_code);

/// Test-only seams for deterministic unit tests (cleared by passing an empty struct).
struct UpdateCacheOverrides {
  std::function<std::string()> base_directory;
  std::function<std::string()> app_identity;
  std::function<std::string()> install_target;
  std::function<int64_t(const std::string& directory)> available_disk_space;
  std::function<int64_t()> now_epoch_seconds;
  int max_download_retries = -1;
  int retry_base_delay_ms = -1;
  int64_t partial_max_age_seconds = -1;
  std::function<HttpResult(const std::string& url, const std::string& destination_path,
                           const HttpProgress& progress, const HttpRequestOptions& options)>
      download;
  std::function<bool(const std::string& downloaded_path, const std::string& format,
                     const std::string& installer_arguments, std::string* error,
                     std::string* error_code)>
      install;
};

void SetUpdateCacheOverridesForTesting(UpdateCacheOverrides overrides);

/// Records and retrieves the most recent DownloadUpdate() transfer summary for diagnostics/tests.
void RecordLastDownloadTransferStats(const DownloadTransferStats& stats);
DownloadTransferStats GetLastDownloadTransferStatsForTesting();

}  // namespace dazzle_updater
