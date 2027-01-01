#include "update_cache.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

#include "ed25519.h"
#include "nlohmann/json.hpp"

namespace dazzle_updater {
namespace {

constexpr int kDefaultMaxDownloadRetries = 3;
constexpr int kDefaultRetryBaseDelayMs = 200;
constexpr int64_t kDefaultPartialMaxAgeSeconds = 7 * 24 * 3600;  // 7 days
constexpr int64_t kMinDiskMarginBytes = 1 * 1024 * 1024;         // 1 MiB
constexpr int64_t kMaxDiskMarginBytes = 16 * 1024 * 1024;        // 16 MiB

std::mutex& OverridesMutex() {
  static std::mutex mutex;
  return mutex;
}

UpdateCacheOverrides& ActiveOverrides() {
  static UpdateCacheOverrides overrides;
  return overrides;
}

DownloadTransferStats& LastTransferStats() {
  static DownloadTransferStats stats;
  return stats;
}

UpdateCacheOverrides SnapshotOverrides() {
  std::lock_guard<std::mutex> lock(OverridesMutex());
  return ActiveOverrides();
}

std::string SanitizeLabel(const std::string& raw, const std::string& fallback) {
  std::string safe;
  safe.reserve(raw.size());
  for (char ch : raw) {
    const unsigned char u = static_cast<unsigned char>(ch);
    if (std::isalnum(u) != 0 || ch == '-' || ch == '_') {
      safe.push_back(static_cast<char>(std::tolower(u)));
    } else if (!safe.empty() && safe.back() != '_') {
      safe.push_back('_');
    }
    if (safe.size() >= 32) {
      break;
    }
  }
  while (!safe.empty() && safe.back() == '_') {
    safe.pop_back();
  }
  return safe.empty() ? fallback : safe;
}

std::string ExtractShortLabel(const std::string& identity) {
  if (identity.empty()) {
    return "app";
  }
  const size_t sep = identity.find_last_of("/\\:");
  const std::string tail = sep == std::string::npos ? identity : identity.substr(sep + 1);
  return SanitizeLabel(tail, "app");
}

std::string JoinPath(const std::string& parent, const std::string& child) {
  if (parent.empty()) {
    return child;
  }
  const char last = parent.back();
  if (last == '/' || last == '\\') {
    return parent + child;
  }
  return parent + "/" + child;
}

bool EndsWith(const std::string& text, const std::string& suffix) {
  return text.size() >= suffix.size() &&
         text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool AtomicWriteJson(const std::string& target_path, const nlohmann::json& doc, std::string* error) {
  namespace fs = std::filesystem;
  const std::string tmp_path = target_path + ".tmp";
  {
    std::ofstream out(fs::u8path(tmp_path), std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error != nullptr) {
        *error = "cannot write metadata file";
      }
      return false;
    }
    const std::string serialized = doc.dump(2);
    out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
    out.flush();
    if (!out.good()) {
      if (error != nullptr) {
        *error = "cannot flush metadata file";
      }
      return false;
    }
  }
  std::error_code ec;
  fs::rename(fs::u8path(tmp_path), fs::u8path(target_path), ec);
  if (ec) {
    std::error_code remove_ec;
    fs::remove(fs::u8path(target_path), remove_ec);
    ec.clear();
    fs::rename(fs::u8path(tmp_path), fs::u8path(target_path), ec);
  }
  if (ec) {
    std::error_code remove_ec;
    fs::remove(fs::u8path(tmp_path), remove_ec);
    if (error != nullptr) {
      *error = "cannot commit metadata file: " + ec.message();
    }
    return false;
  }
  return true;
}

int64_t FileAgeSeconds(const std::filesystem::path& path, int64_t now_epoch) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto ftime = fs::last_write_time(path, ec);
  if (ec) {
    return 0;
  }
  const auto now_file = fs::file_time_type::clock::now();
  const auto system_now = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
  const auto delta = std::chrono::duration_cast<std::chrono::seconds>(now_file - ftime).count();
  const int64_t file_epoch = system_now - delta;
  return now_epoch > file_epoch ? (now_epoch - file_epoch) : 0;
}

}  // namespace

std::string CurrentCacheBaseDirectory() {
  const auto overrides = SnapshotOverrides();
  if (overrides.base_directory) {
    return overrides.base_directory();
  }
  return DownloadDirectory();
}

std::string CurrentAppIdentity() {
  const auto overrides = SnapshotOverrides();
  if (overrides.app_identity) {
    return overrides.app_identity();
  }
  std::string identity = AppIdentityFromPlatform();
  if (!identity.empty()) {
    return identity;
  }
  identity = AppNameFromPlatform();
  return identity.empty() ? "default-app" : identity;
}

std::string CurrentInstallTarget() {
  const auto overrides = SnapshotOverrides();
  if (overrides.install_target) {
    return overrides.install_target();
  }
  return InstallTargetFromPlatform();
}

int64_t CurrentEpochSeconds() {
  const auto overrides = SnapshotOverrides();
  if (overrides.now_epoch_seconds) {
    return overrides.now_epoch_seconds();
  }
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

int EffectiveMaxDownloadRetries() {
  const auto overrides = SnapshotOverrides();
  return overrides.max_download_retries >= 0 ? overrides.max_download_retries
                                             : kDefaultMaxDownloadRetries;
}

int EffectiveRetryBaseDelayMs() {
  const auto overrides = SnapshotOverrides();
  return overrides.retry_base_delay_ms >= 0 ? overrides.retry_base_delay_ms
                                            : kDefaultRetryBaseDelayMs;
}

int64_t EffectivePartialMaxAgeSeconds() {
  const auto overrides = SnapshotOverrides();
  return overrides.partial_max_age_seconds >= 0 ? overrides.partial_max_age_seconds
                                                : kDefaultPartialMaxAgeSeconds;
}

AppCachePaths ComputeAppCachePaths(const std::string& base_directory,
                                   const std::string& app_identity) {
  AppCachePaths paths;
  const std::string identity =
      app_identity.empty() ? std::string("default-app") : app_identity;
  const std::string app_hash = ComputeSha512Hex(identity).substr(0, 16);
  const std::string app_scope = ExtractShortLabel(identity) + "-" + app_hash;
  paths.app_dir = JoinPath(JoinPath(base_directory, "apps"), app_scope);
  paths.app_lock_path = JoinPath(paths.app_dir, "update.lock");
  paths.install_handoff_path = JoinPath(paths.app_dir, "install_handoff.json");
  return paths;
}

AssetCachePaths ComputeAssetCachePaths(const std::string& base_directory,
                                       const AssetCacheDescriptor& descriptor) {
  AssetCachePaths paths;
  const AppCachePaths app_paths = ComputeAppCachePaths(base_directory, descriptor.app_identity);

  const std::string asset_fingerprint =
      descriptor.version + "\n" + descriptor.channel + "\n" + descriptor.distribution + "\n" +
      descriptor.platform + "\n" + descriptor.arch + "\n" + descriptor.format + "\n" +
      descriptor.download_url + "\n" + descriptor.signature;
  paths.asset_key = ComputeSha512Hex(asset_fingerprint).substr(0, 32);

  paths.app_dir = app_paths.app_dir;
  paths.app_lock_path = app_paths.app_lock_path;
  paths.assets_root = JoinPath(paths.app_dir, "assets");
  paths.asset_dir = JoinPath(paths.assets_root, paths.asset_key);
  paths.asset_lock_path = JoinPath(paths.asset_dir, "asset.lock");
  const std::string file_name =
      descriptor.file_name.empty() ? std::string("update") : descriptor.file_name;
  paths.package_path = JoinPath(paths.asset_dir, file_name);
  paths.part_path = paths.package_path + ".part";
  paths.part_meta_path = paths.part_path + ".meta";
  paths.metadata_path = JoinPath(paths.asset_dir, "staged.json");
  return paths;
}

bool WriteInstallHandoffRecord(const std::string& path, const InstallHandoffRecord& record,
                               std::string* error) {
  if (path.empty()) {
    if (error != nullptr) {
      *error = "empty install handoff path";
    }
    return false;
  }
  namespace fs = std::filesystem;
  const fs::path parent = fs::u8path(path).parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    fs::create_directories(parent, ec);
    if (ec) {
      if (error != nullptr) {
        *error = "cannot create install handoff directory: " + ec.message();
      }
      return false;
    }
  }
  nlohmann::json doc = {
      {"schema", 1},
      {"appIdentity", record.app_identity},
      {"installTarget", record.install_target},
      {"fromVersion", record.from_version},
      {"targetVersion", record.target_version},
      {"format", record.format},
      {"status", record.status},
      {"errorCode", record.error_code},
      {"errorMessage", record.error_message},
      {"updatedAt", record.updated_at_epoch_sec},
  };
  return AtomicWriteJson(path, doc, error);
}

bool ReadInstallHandoffRecord(const std::string& path, InstallHandoffRecord* out) {
  if (path.empty() || out == nullptr) {
    return false;
  }
  std::ifstream stream(std::filesystem::u8path(path), std::ios::binary);
  if (!stream) {
    return false;
  }
  nlohmann::json doc = nlohmann::json::parse(stream, nullptr, /*allow_exceptions=*/false);
  if (doc.is_discarded() || !doc.is_object() || doc.value("schema", 0) != 1) {
    return false;
  }
  InstallHandoffRecord record;
  record.app_identity = doc.value("appIdentity", std::string());
  record.install_target = doc.value("installTarget", std::string());
  record.from_version = doc.value("fromVersion", std::string());
  record.target_version = doc.value("targetVersion", std::string());
  record.format = doc.value("format", std::string());
  record.status = doc.value("status", std::string());
  record.error_code = doc.value("errorCode", std::string());
  record.error_message = doc.value("errorMessage", std::string());
  record.updated_at_epoch_sec = doc.value("updatedAt", static_cast<int64_t>(0));
  if (record.status.empty() || record.target_version.empty()) {
    return false;
  }
  *out = std::move(record);
  return true;
}

void RemoveInstallHandoffRecord(const std::string& path) {
  if (path.empty()) {
    return;
  }
  std::error_code ec;
  std::filesystem::remove(std::filesystem::u8path(path), ec);
  std::filesystem::remove(std::filesystem::u8path(path + ".tmp"), ec);
}

bool EnsureAssetCacheDirectories(const AssetCachePaths& paths, std::string* error) {
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::u8path(paths.asset_dir), ec);
  if (ec) {
    if (error != nullptr) {
      *error = "cannot create update cache directory: " + ec.message();
    }
    return false;
  }
  return true;
}

bool ReadPartialDownloadMetadata(const std::string& meta_path, PartialDownloadMetadata* out) {
  if (out == nullptr) {
    return false;
  }
  std::ifstream stream(std::filesystem::u8path(meta_path), std::ios::binary);
  if (!stream) {
    return false;
  }
  nlohmann::json doc = nlohmann::json::parse(stream, nullptr, /*allow_exceptions=*/false);
  if (doc.is_discarded() || !doc.is_object() || doc.value("schema", 0) != 1) {
    return false;
  }
  out->url = doc.value("url", std::string());
  out->signature = doc.value("signature", std::string());
  out->etag = doc.value("etag", std::string());
  out->last_modified = doc.value("lastModified", std::string());
  out->accept_ranges_bytes = doc.value("acceptRangesBytes", false);
  out->total_size = doc.value("totalSize", static_cast<int64_t>(0));
  out->updated_at_epoch_sec = doc.value("updatedAtEpochSec", static_cast<int64_t>(0));
  return !out->url.empty() && !out->signature.empty();
}

bool WritePartialDownloadMetadata(const std::string& meta_path,
                                  const PartialDownloadMetadata& meta) {
  nlohmann::json doc = {
      {"schema", 1},
      {"url", meta.url},
      {"signature", meta.signature},
      {"etag", meta.etag},
      {"lastModified", meta.last_modified},
      {"acceptRangesBytes", meta.accept_ranges_bytes},
      {"totalSize", meta.total_size},
      {"updatedAtEpochSec",
       meta.updated_at_epoch_sec > 0 ? meta.updated_at_epoch_sec : CurrentEpochSeconds()},
  };
  return AtomicWriteJson(meta_path, doc, nullptr);
}

void RemovePartialDownloadFiles(const std::string& part_path, const std::string& meta_path) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (!part_path.empty()) {
    fs::remove(fs::u8path(part_path), ec);
  }
  ec.clear();
  if (!meta_path.empty()) {
    fs::remove(fs::u8path(meta_path), ec);
  }
}

std::string SelectResumeValidator(const PartialDownloadMetadata& meta) {
  if (!meta.accept_ranges_bytes) {
    return "";
  }
  if (IsStrongETag(meta.etag)) {
    return meta.etag;
  }
  if (!meta.last_modified.empty() && IsValidHttpHeaderValue(meta.last_modified)) {
    return meta.last_modified;
  }
  return "";
}

bool DoesResponseMatchResumeValidator(const PartialDownloadMetadata& meta,
                                      const HttpResult& response) {
  if (IsStrongETag(meta.etag)) {
    if (!response.etag.empty() && response.etag != meta.etag) {
      return false;
    }
  } else if (!meta.last_modified.empty()) {
    if (!response.last_modified.empty() && response.last_modified != meta.last_modified) {
      return false;
    }
  }
  if (meta.total_size > 0 && response.total_size > 0 && response.total_size != meta.total_size) {
    return false;
  }
  return true;
}

bool CheckDownloadDiskSpace(const std::string& directory, int64_t expected_total_bytes,
                            int64_t existing_part_bytes, std::string* error) {
  int64_t required = kMaxDiskMarginBytes;
  if (expected_total_bytes > 0) {
    const int64_t remaining = expected_total_bytes > existing_part_bytes
                                  ? (expected_total_bytes - existing_part_bytes)
                                  : 0;
    const int64_t margin =
        std::min<int64_t>(kMaxDiskMarginBytes, remaining / 10 + kMinDiskMarginBytes);
    required = remaining + margin;
  }

  int64_t available = -1;
  const auto overrides = SnapshotOverrides();
  if (overrides.available_disk_space) {
    available = overrides.available_disk_space(directory);
  }
  if (available < 0) {
    std::error_code ec;
    const auto info = std::filesystem::space(std::filesystem::u8path(directory), ec);
    if (ec) {
      // If the filesystem cannot report free space, do not block the download up front.
      return true;
    }
    available = info.available > static_cast<uintmax_t>(INT64_MAX)
                    ? INT64_MAX
                    : static_cast<int64_t>(info.available);
  }
  if (available < required) {
    if (error != nullptr) {
      *error = "insufficient disk space in update cache (need " + std::to_string(required) +
               " bytes, available " + std::to_string(available) + " bytes)";
    }
    return false;
  }
  return true;
}

void PruneExpiredPartialFiles(const std::string& app_dir, const std::string& keep_asset_key,
                              int64_t max_age_seconds) {
  namespace fs = std::filesystem;
  const fs::path assets_root = fs::u8path(JoinPath(app_dir, "assets"));
  std::error_code ec;
  if (!fs::is_directory(assets_root, ec)) {
    return;
  }
  const int64_t now = CurrentEpochSeconds();

  for (const fs::directory_entry& entry : fs::directory_iterator(assets_root, ec)) {
    if (ec) {
      break;
    }
    std::error_code entry_ec;
    if (!entry.is_directory(entry_ec)) {
      continue;
    }
    const std::string lock_path = JoinPath(entry.path().u8string(), "asset.lock");
    std::unique_ptr<FileLock> exclusive_lock;
    if (TryAcquireFileLock(lock_path, /*exclusive=*/true, &exclusive_lock) !=
        FileLockStatus::kAcquired) {
      continue;  // another live process is using this asset
    }

    bool has_staged_metadata = false;
    bool has_live_part = false;
    std::error_code iter_ec;
    for (const fs::directory_entry& child : fs::directory_iterator(entry.path(), iter_ec)) {
      if (iter_ec) {
        break;
      }
      const std::string name = child.path().filename().u8string();
      if (name == "staged.json") {
        has_staged_metadata = true;
        continue;
      }
      if (EndsWith(name, ".part.meta")) {
        PartialDownloadMetadata meta;
        const bool parsed = ReadPartialDownloadMetadata(child.path().u8string(), &meta);
        const int64_t age = (parsed && meta.updated_at_epoch_sec > 0)
                                ? (now - meta.updated_at_epoch_sec)
                                : FileAgeSeconds(child.path(), now);
        if (!parsed || age > max_age_seconds) {
          const std::string part_path =
              child.path().u8string().substr(0, child.path().u8string().size() - 5);
          RemovePartialDownloadFiles(part_path, child.path().u8string());
        } else {
          has_live_part = true;
        }
      } else if (EndsWith(name, ".part")) {
        const std::string meta_path = child.path().u8string() + ".meta";
        PartialDownloadMetadata meta;
        const bool has_meta = ReadPartialDownloadMetadata(meta_path, &meta);
        const int64_t age = (has_meta && meta.updated_at_epoch_sec > 0)
                                ? (now - meta.updated_at_epoch_sec)
                                : FileAgeSeconds(child.path(), now);
        if (age > max_age_seconds) {
          RemovePartialDownloadFiles(child.path().u8string(), meta_path);
        } else {
          has_live_part = true;
        }
      } else if (EndsWith(name, ".tmp")) {
        if (FileAgeSeconds(child.path(), now) > max_age_seconds) {
          std::error_code rm_ec;
          fs::remove(child.path(), rm_ec);
        }
      }
    }

    exclusive_lock.reset();
    const std::string key = entry.path().filename().u8string();
    if (key != keep_asset_key && !has_staged_metadata && !has_live_part) {
      std::error_code rm_ec;
      fs::remove_all(entry.path(), rm_ec);
    }
  }
}

bool StageVerifiedPartFile(const std::string& part_path, const std::string& final_path,
                           const std::string& expected_sha512, int64_t expected_size,
                           std::string* error) {
  namespace fs = std::filesystem;
  const fs::path src = fs::u8path(part_path);
  const fs::path dst = fs::u8path(final_path);

  std::error_code ec;
  if (fs::is_regular_file(dst, ec)) {
    std::string existing_sha512;
    int64_t existing_size = 0;
    if (ComputeFileSha512Hex(final_path, &existing_sha512, &existing_size) &&
        existing_size == expected_size && existing_sha512 == expected_sha512) {
      fs::remove(src, ec);
      return true;
    }
  }

  ec.clear();
  fs::rename(src, dst, ec);
  if (ec) {
    std::error_code remove_ec;
    fs::remove(dst, remove_ec);
    ec.clear();
    fs::rename(src, dst, ec);
  }
  if (ec) {
    if (error != nullptr) {
      *error = "cannot stage verified update package: " + ec.message();
    }
    return false;
  }
  return true;
}

bool WriteStagedUpdateMetadata(const StagedUpdateRecord& record, std::string* error) {
  nlohmann::json doc = {
      {"schema", 1},
      {"appIdentity", record.app_identity},
      {"installTarget", record.install_target},
      {"version", record.version},
      {"channel", record.channel},
      {"distribution", record.distribution},
      {"format", record.format},
      {"url", record.download_url},
      {"signature", record.signature},
      {"fileName", record.file_name},
      {"size", record.size},
      {"sha512", record.sha512},
      {"bytesTransferred", record.bytes_transferred},
      {"resumed", record.resumed},
      {"attempts", record.attempts},
  };
  return AtomicWriteJson(record.metadata_path, doc, error);
}

void PruneUnusedAssets(const std::string& app_dir, const std::string& keep_asset_key) {
  namespace fs = std::filesystem;
  const fs::path assets_root = fs::u8path(JoinPath(app_dir, "assets"));
  std::error_code ec;
  if (!fs::is_directory(assets_root, ec)) {
    return;
  }

  for (const fs::directory_entry& entry : fs::directory_iterator(assets_root, ec)) {
    if (ec) {
      break;
    }
    std::error_code entry_ec;
    if (!entry.is_directory(entry_ec)) {
      continue;
    }
    const std::string key = entry.path().filename().u8string();
    if (key == keep_asset_key) {
      std::error_code iter_ec;
      for (const fs::directory_entry& child : fs::directory_iterator(entry.path(), iter_ec)) {
        if (iter_ec) {
          break;
        }
        const std::string name = child.path().filename().u8string();
        if (EndsWith(name, ".part") || EndsWith(name, ".part.meta") || EndsWith(name, ".tmp")) {
          std::error_code rm_ec;
          fs::remove(child.path(), rm_ec);
        }
      }
      continue;
    }
    const std::string lock_path = JoinPath(entry.path().u8string(), "asset.lock");
    std::unique_ptr<FileLock> exclusive_asset_lock;
    if (TryAcquireFileLock(lock_path, /*exclusive=*/true, &exclusive_asset_lock) !=
        FileLockStatus::kAcquired) {
      continue;
    }
    exclusive_asset_lock.reset();
    std::error_code rm_ec;
    fs::remove_all(entry.path(), rm_ec);
  }
}

bool VerifyStagedUpdateForInstall(const StagedUpdateRecord& record,
                                  const std::string& current_public_key,
                                  const std::string& current_signature,
                                  const std::string& current_format,
                                  const std::string& current_version, std::string* error,
                                  std::string* error_code) {
  namespace fs = std::filesystem;
  auto fail = [error, error_code](const std::string& code, const std::string& message) {
    if (error != nullptr) {
      *error = message;
    }
    if (error_code != nullptr) {
      *error_code = code;
    }
    return false;
  };

  // 1. Verify application identity and installation target still match what was staged.
  const std::string current_identity = CurrentAppIdentity();
  const std::string current_target = CurrentInstallTarget();
  if (current_identity != record.app_identity || current_target != record.install_target) {
    return fail("target-mismatch", "the installation target no longer matches the staged update");
  }
  if (!record.install_target.empty()) {
    std::error_code target_ec;
    if (!fs::exists(fs::u8path(record.install_target), target_ec)) {
      return fail("target-mismatch",
                  "the installation target no longer exists at " + record.install_target);
    }
  }

  // 2. Verify staged package still exists as a regular file.
  std::error_code pkg_ec;
  if (record.package_path.empty() ||
      !fs::is_regular_file(fs::u8path(record.package_path), pkg_ec)) {
    return fail("package-missing", "the downloaded update package is missing");
  }

  // 3. Verify staged.json metadata matches the staged package and target.
  {
    std::ifstream meta_stream(fs::u8path(record.metadata_path), std::ios::binary);
    if (!meta_stream) {
      return fail("target-mismatch", "the staged update metadata is missing");
    }
    nlohmann::json doc = nlohmann::json::parse(meta_stream, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded() || !doc.is_object() || doc.value("schema", 0) != 1 ||
        doc.value("appIdentity", std::string()) != record.app_identity ||
        doc.value("installTarget", std::string()) != record.install_target ||
        doc.value("version", std::string()) != record.version ||
        doc.value("format", std::string()) != record.format ||
        doc.value("url", std::string()) != record.download_url ||
        doc.value("signature", std::string()) != record.signature ||
        doc.value("fileName", std::string()) != record.file_name ||
        doc.value("sha512", std::string()) != record.sha512 ||
        doc.value("size", static_cast<int64_t>(-1)) != record.size) {
      return fail("target-mismatch",
                  "the staged update metadata does not match the installation target");
    }
  }

  // 4. Verify key/release consistency, file digest, and Ed25519 signature in one streaming pass.
  if (current_public_key.empty() || current_public_key != record.public_key ||
      current_signature != record.signature || current_format != record.format ||
      current_version != record.version) {
    return fail("signature", "the update signing key or release metadata changed after download");
  }

  std::string actual_sha512;
  int64_t actual_size = 0;
  bool verified = false;
  try {
    verified = VerifyFileSignatureAndHash(current_public_key, record.signature, record.package_path,
                                          &actual_sha512, &actual_size);
  } catch (...) {
    verified = false;
  }
  if (!verified || actual_size != record.size || actual_sha512 != record.sha512) {
    return fail("signature",
                "the downloaded update package changed or failed signature verification before "
                "installation");
  }

  return true;
}

HttpResult PerformPackageDownload(const std::string& url, const std::string& destination_path,
                                  const HttpProgress& progress,
                                  const HttpRequestOptions& options) {
  const auto overrides = SnapshotOverrides();
  if (overrides.download) {
    return overrides.download(url, destination_path, progress, options);
  }
  return HttpClient::GetInstance().Get(url, destination_path, progress, options);
}

bool PerformPackageInstall(const std::string& downloaded_path, const std::string& format,
                           const std::string& installer_arguments, std::string* error,
                           std::string* error_code) {
  const auto overrides = SnapshotOverrides();
  if (overrides.install) {
    return overrides.install(downloaded_path, format, installer_arguments, error, error_code);
  }
  return InstallDownloadedUpdate(downloaded_path, format, installer_arguments, error, error_code);
}

void SetUpdateCacheOverridesForTesting(UpdateCacheOverrides overrides) {
  std::lock_guard<std::mutex> lock(OverridesMutex());
  ActiveOverrides() = std::move(overrides);
}

void RecordLastDownloadTransferStats(const DownloadTransferStats& stats) {
  std::lock_guard<std::mutex> lock(OverridesMutex());
  LastTransferStats() = stats;
}

DownloadTransferStats GetLastDownloadTransferStatsForTesting() {
  std::lock_guard<std::mutex> lock(OverridesMutex());
  return LastTransferStats();
}

}  // namespace dazzle_updater
