#include "update_cache.h"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

#include "ed25519.h"
#include "nlohmann/json.hpp"

namespace dazzle_updater {
namespace {

std::mutex& OverridesMutex() {
  static std::mutex mutex;
  return mutex;
}

UpdateCacheOverrides& ActiveOverrides() {
  static UpdateCacheOverrides overrides;
  return overrides;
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

AssetCachePaths ComputeAssetCachePaths(const std::string& base_directory,
                                       const AssetCacheDescriptor& descriptor) {
  AssetCachePaths paths;
  const std::string identity =
      descriptor.app_identity.empty() ? std::string("default-app") : descriptor.app_identity;
  const std::string app_hash = ComputeSha512Hex(identity).substr(0, 16);
  const std::string app_scope = ExtractShortLabel(identity) + "-" + app_hash;

  const std::string asset_fingerprint =
      descriptor.version + "\n" + descriptor.channel + "\n" + descriptor.distribution + "\n" +
      descriptor.platform + "\n" + descriptor.arch + "\n" + descriptor.format + "\n" +
      descriptor.download_url + "\n" + descriptor.signature;
  paths.asset_key = ComputeSha512Hex(asset_fingerprint).substr(0, 32);

  paths.app_dir = JoinPath(JoinPath(base_directory, "apps"), app_scope);
  paths.app_lock_path = JoinPath(paths.app_dir, "update.lock");
  paths.assets_root = JoinPath(paths.app_dir, "assets");
  paths.asset_dir = JoinPath(paths.assets_root, paths.asset_key);
  paths.asset_lock_path = JoinPath(paths.asset_dir, "asset.lock");
  const std::string file_name =
      descriptor.file_name.empty() ? std::string("update") : descriptor.file_name;
  paths.package_path = JoinPath(paths.asset_dir, file_name);
  paths.part_path = paths.package_path + ".part";
  paths.metadata_path = JoinPath(paths.asset_dir, "staged.json");
  return paths;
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
    // On some filesystems/Windows builds, replacing an existing file requires removing it
    // first. Only remove if rename failed, then retry.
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
  namespace fs = std::filesystem;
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
  };
  const std::string tmp_path = record.metadata_path + ".tmp";
  {
    std::ofstream out(fs::u8path(tmp_path), std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error != nullptr) {
        *error = "cannot write staged update metadata";
      }
      return false;
    }
    const std::string serialized = doc.dump(2);
    out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
    out.flush();
    if (!out.good()) {
      if (error != nullptr) {
        *error = "cannot flush staged update metadata";
      }
      return false;
    }
  }
  std::error_code ec;
  fs::rename(fs::u8path(tmp_path), fs::u8path(record.metadata_path), ec);
  if (ec) {
    std::error_code remove_ec;
    fs::remove(fs::u8path(record.metadata_path), remove_ec);
    ec.clear();
    fs::rename(fs::u8path(tmp_path), fs::u8path(record.metadata_path), ec);
  }
  if (ec) {
    std::error_code remove_ec;
    fs::remove(fs::u8path(tmp_path), remove_ec);
    if (error != nullptr) {
      *error = "cannot commit staged update metadata: " + ec.message();
    }
    return false;
  }
  return true;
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
      // Remove leftover temporary files inside the active asset directory.
      std::error_code iter_ec;
      for (const fs::directory_entry& child : fs::directory_iterator(entry.path(), iter_ec)) {
        if (iter_ec) {
          break;
        }
        const std::string name = child.path().filename().u8string();
        if (EndsWith(name, ".part") || EndsWith(name, ".tmp")) {
          std::error_code rm_ec;
          fs::remove(child.path(), rm_ec);
        }
      }
      continue;
    }
    // Only remove another asset directory if no live process holds a shared lock on it.
    const std::string lock_path = JoinPath(entry.path().u8string(), "asset.lock");
    std::unique_ptr<FileLock> exclusive_asset_lock;
    if (TryAcquireFileLock(lock_path, /*exclusive=*/true, &exclusive_asset_lock) !=
        FileLockStatus::kAcquired) {
      continue;
    }
    // Release the handle before remove_all so Windows allows deleting the lock file while
    // the caller still holds the app-level exclusive update.lock.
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
      return fail("target-mismatch", "the installation target no longer exists at " +
                                         record.install_target);
    }
  }

  // 2. Verify staged package still exists as a regular file.
  std::error_code pkg_ec;
  if (record.package_path.empty() || !fs::is_regular_file(fs::u8path(record.package_path), pkg_ec)) {
    return fail("package-missing", "the downloaded update package is missing");
  }

  // 3. Verify staged.json metadata matches the staged package and target.
  {
    std::ifstream meta_stream(fs::u8path(record.metadata_path), std::ios::binary);
    if (!meta_stream) {
      return fail("target-mismatch", "the staged update metadata is missing");
    }
    nlohmann::json doc = nlohmann::json::parse(meta_stream, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded() || !doc.is_object() ||
        doc.value("schema", 0) != 1 ||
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

  // 4. Verify key/release consistency, file digest, and Ed25519 signature right before install.
  if (current_public_key.empty() || current_public_key != record.public_key ||
      current_signature != record.signature || current_format != record.format ||
      current_version != record.version) {
    return fail("signature",
                "the update signing key or release metadata changed after download");
  }

  std::string actual_sha512;
  int64_t actual_size = 0;
  if (!ComputeFileSha512Hex(record.package_path, &actual_sha512, &actual_size) ||
      actual_size != record.size || actual_sha512 != record.sha512) {
    return fail("signature", "the downloaded update package changed before installation");
  }

  bool verified = false;
  try {
    verified = VerifyFileSignature(current_public_key, record.signature, record.package_path);
  } catch (...) {
    verified = false;
  }
  if (!verified) {
    return fail("signature",
                "the downloaded update package failed signature verification before installation");
  }

  return true;
}

HttpResult PerformPackageDownload(const std::string& url, const std::string& destination_path,
                                  const HttpProgress& progress) {
  const auto overrides = SnapshotOverrides();
  if (overrides.download) {
    return overrides.download(url, destination_path, progress);
  }
  return HttpClient::GetInstance().Get(url, destination_path, progress);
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

}  // namespace dazzle_updater
