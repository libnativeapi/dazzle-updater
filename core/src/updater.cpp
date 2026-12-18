#include "updater.h"

#include "ed25519.h"
#include "foundation/http.h"
#include "foundation/system.h"
#include "store_target.h"
#include "update_cache.h"
#include "update_source.h"

#include <cstdio>
#include <filesystem>
#include <string>

namespace dazzle_updater {
namespace {

constexpr const char* kBusy = "another operation is in progress";
constexpr const char* kUnsupported = "not supported on this platform";
constexpr const char* kDefaultSource = "release-index";

/// Clears the "an action is running" flag when the action ends, however it ends.
class ActionScope {
 public:
  ActionScope(std::mutex& mutex, bool& running) : mutex_(mutex), running_(running) {}
  ~ActionScope() {
    std::lock_guard<std::mutex> lock(mutex_);
    running_ = false;
  }
  ActionScope(const ActionScope&) = delete;
  ActionScope& operator=(const ActionScope&) = delete;

 private:
  std::mutex& mutex_;
  bool& running_;
};

/// The last path component of a URL, reduced to characters that are safe in a file name,
/// for use as the download's name in the cache directory.
std::string FileNameFromUrl(const std::string& url) {
  std::string path = url;
  const size_t query = path.find_first_of("?#");
  if (query != std::string::npos) {
    path = path.substr(0, query);
  }
  const size_t slash = path.find_last_of('/');
  const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
  std::string safe;
  for (char character : name) {
    const bool allowed = (character >= 'a' && character <= 'z') ||
                         (character >= 'A' && character <= 'Z') ||
                         (character >= '0' && character <= '9') || character == '.' ||
                         character == '-' || character == '_';
    if (allowed) {
      safe.push_back(character);
    }
  }
  if (safe.empty() || safe[0] == '.') {
    return "update";
  }
  return safe;
}

}  // namespace

struct Updater::StagedState {
  StagedUpdateRecord record;
  std::unique_ptr<FileLock> asset_lock;
};

Updater::Updater() = default;

Updater::~Updater() = default;

Updater& Updater::GetInstance() {
  static Updater instance;
  return instance;
}

void Updater::ClearResultLocked() {
  update_available_ = false;
  update_version_.clear();
  update_display_version_.clear();
  update_channel_.clear();
  update_distribution_.clear();
  update_action_.clear();
  update_platform_.clear();
  update_arch_.clear();
  update_release_notes_.clear();
  update_release_notes_url_.clear();
  update_download_url_.clear();
  update_signature_.clear();
  update_format_.clear();
  update_installer_arguments_.clear();
  update_store_app_id_.clear();
  update_store_url_.clear();
  update_size_ = 0;
  update_downloaded_ = false;
  downloaded_path_.clear();
  staged_state_.reset();
  download_progress_ = 0.0;
  cancel_requested_ = false;
  error_message_.clear();
  error_code_.clear();
}

void Updater::SetSource(const std::string& name) {
  std::lock_guard<std::mutex> lock(mutex_);
  source_ = name;
}

std::string Updater::GetSource() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return source_.empty() ? std::string(kDefaultSource) : source_;
}

void Updater::SetCurrentVersion(const std::string& version) {
  std::lock_guard<std::mutex> lock(mutex_);
  current_version_ = version;
}

std::string Updater::GetCurrentVersion() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!current_version_.empty()) {
    return current_version_;
  }
  try {
    return AppVersionFromPlatform();
  } catch (...) {
    return "";
  }
}

void Updater::SetPublicKey(const std::string& public_key) {
  std::lock_guard<std::mutex> lock(mutex_);
  public_key_ = public_key;
}

std::string Updater::GetPublicKey() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return public_key_;
}

void Updater::SetChannel(const std::string& channel) {
  std::lock_guard<std::mutex> lock(mutex_);
  channel_ = channel.empty() ? std::string() : ToLowerAscii(channel);
}

std::string Updater::GetChannel() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return NormalizeChannel(channel_);
}

void Updater::SetDistribution(const std::string& distribution) {
  std::lock_guard<std::mutex> lock(mutex_);
  distribution_ = distribution.empty() ? std::string() : ToLowerAscii(distribution);
}

std::string Updater::GetDistribution() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return NormalizeDistribution(distribution_);
}

void Updater::SetStoreAppId(const std::string& app_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  store_app_id_ = app_id;
}

std::string Updater::GetStoreAppId() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return store_app_id_;
}

void Updater::SetStoreUrl(const std::string& url) {
  std::lock_guard<std::mutex> lock(mutex_);
  store_url_ = url;
}

std::string Updater::GetStoreUrl() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return store_url_;
}

bool Updater::CheckForUpdates() {
  UpdateSource* source = nullptr;
  UpdateQuery query;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (action_running_) {
      error_message_ = kBusy;
      error_code_ = "busy";
      return false;
    }
    if (!SystemSupportsCheck()) {
      error_message_ = kUnsupported;
      error_code_ = "unsupported-platform";
      return false;
    }
    ClearResultLocked();
    const std::string channel = NormalizeChannel(channel_);
    if (!IsValidChannel(channel)) {
      error_message_ = "the channel \"" + channel_ + "\" is not supported";
      error_code_ = "invalid-channel";
      return false;
    }
    const std::string distribution = NormalizeDistribution(distribution_);
    if (!IsValidDistribution(distribution)) {
      error_message_ = "the distribution \"" + distribution_ + "\" is not supported";
      error_code_ = "invalid-distribution";
      return false;
    }
    const std::string name = source_.empty() ? std::string(kDefaultSource) : source_;
    source = FindUpdateSource(name);
    if (source == nullptr) {
      error_message_ = "no update source is registered as \"" + name + "\"";
      error_code_ = "unknown-source";
      return false;
    }
    // A snapshot: changing the source or its configuration during the query does not
    // affect this check. The public API never throws, so a failing platform seam is
    // reported like any other failure.
    try {
      query.current_version =
          current_version_.empty() ? AppVersionFromPlatform() : current_version_;
      query.platform = SystemName();
      query.arch = SystemArch();
      query.system_version = SystemVersion();
      query.channel = channel;
      query.distribution = distribution;
      query.supported_formats = SystemSupportedInstallFormats();
    } catch (...) {
      error_message_ = "the platform could not report the machine's version";
      error_code_ = "unsupported-platform";
      return false;
    }
    if (query.current_version.empty()) {
      error_message_ = "the current version is unknown; set it with SetCurrentVersion()";
      error_code_ = "invalid-version";
      return false;
    }
    action_running_ = true;
  }
  ActionScope scope(mutex_, action_running_);

  Release release;
  bool found = false;
  std::string error;
  std::string error_code;
  bool queried = false;
  try {
    queried = source->FindUpdate(query, &release, &found, &error, &error_code);
  } catch (...) {
    error = "the update source failed unexpectedly";
    error_code = "invalid-index";
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (!queried) {
    error_message_ = error.empty() ? "the update query failed" : error;
    error_code_ = error_code.empty() ? "invalid-index" : error_code;
    return false;
  }
  if (found) {
    const bool is_store = IsStoreDistribution(query.distribution);
    if (!is_store &&
        (release.download_url.empty() || release.signature.empty() || release.format.empty())) {
      error_message_ = "the standalone update is missing a signed installer";
      error_code_ = "invalid-index";
      return false;
    }
    update_available_ = true;
    update_version_ = release.version;
    update_display_version_ =
        release.display_version.empty() ? release.version : release.display_version;
    update_channel_ = query.channel;
    update_distribution_ = query.distribution;
    update_action_ = is_store ? "open-store" : "install";
    update_platform_ = query.platform;
    update_arch_ = query.arch;
    update_release_notes_ = release.release_notes;
    update_release_notes_url_ = release.release_notes_url;
    if (is_store) {
      // Store distributions never carry standalone package metadata or trigger self-update.
      update_store_app_id_ = release.store_app_id;
      update_store_url_ = release.store_url;
    } else {
      update_download_url_ = release.download_url;
      update_signature_ = release.signature;
      update_format_ = release.format;
      update_installer_arguments_ = release.installer_arguments;
      update_size_ = release.size;
    }
  }
  return true;
}

bool Updater::IsUpdateAvailable() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return update_available_;
}

std::string Updater::GetUpdateVersion() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return update_available_ ? update_version_ : std::string();
}

std::string Updater::GetUpdateDisplayVersion() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return update_available_ ? update_display_version_ : std::string();
}

std::string Updater::GetUpdateReleaseNotes() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return update_available_ ? update_release_notes_ : std::string();
}

std::string Updater::GetUpdateReleaseNotesUrl() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return update_available_ ? update_release_notes_url_ : std::string();
}

int64_t Updater::GetUpdateSize() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return update_available_ ? update_size_ : 0;
}

std::string Updater::GetUpdateChannel() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return update_available_ ? update_channel_ : std::string();
}

std::string Updater::GetUpdateDistribution() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return update_available_ ? update_distribution_ : std::string();
}

std::string Updater::GetUpdateAction() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return update_available_ ? update_action_ : std::string();
}

std::string Updater::GetUpdateStoreUrl() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!update_available_ || update_action_ != "open-store") {
    return "";
  }
  const StoreTarget target = ResolveStoreTarget(update_distribution_, update_platform_,
                                                store_app_id_, store_url_, update_store_app_id_,
                                                update_store_url_);
  return target.valid ? target.display_url : std::string();
}

bool Updater::DownloadUpdate() {
  std::string url;
  std::string signature;
  std::string public_key;
  AssetCacheDescriptor descriptor;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (action_running_) {
      error_message_ = kBusy;
      error_code_ = "busy";
      return false;
    }
    if (!update_available_) {
      error_message_ = "there is no update to download";
      error_code_ = "no-update";
      return false;
    }
    if (update_action_ != "install") {
      error_message_ = "store updates cannot be downloaded; use OpenUpdateStore()";
      error_code_ = "no-update";
      return false;
    }
    if (!SystemSupportsDownload()) {
      error_message_ = kUnsupported;
      error_code_ = "unsupported-platform";
      return false;
    }
    // Verification is mandatory, so both the key and the release's signature must exist.
    if (public_key_.empty()) {
      error_message_ = "no public key is set, so the update cannot be verified";
      error_code_ = "signature";
      return false;
    }
    if (update_signature_.empty()) {
      error_message_ = "the update carries no signature";
      error_code_ = "signature";
      return false;
    }
    if (update_download_url_.empty()) {
      error_message_ = "the update has no download url";
      error_code_ = "invalid-index";
      return false;
    }
    update_downloaded_ = false;
    downloaded_path_.clear();
    staged_state_.reset();
    download_progress_ = 0.0;
    cancel_requested_ = false;
    error_message_.clear();
    error_code_.clear();
    url = update_download_url_;
    signature = update_signature_;
    public_key = public_key_;
    descriptor.version = update_version_;
    descriptor.channel = update_channel_;
    descriptor.distribution = update_distribution_;
    descriptor.platform = update_platform_;
    descriptor.arch = update_arch_;
    descriptor.format = update_format_;
    descriptor.download_url = update_download_url_;
    descriptor.signature = update_signature_;
    descriptor.file_name = FileNameFromUrl(url);
    action_running_ = true;
  }
  ActionScope scope(mutex_, action_running_);

  std::string base_directory;
  try {
    base_directory = CurrentCacheBaseDirectory();
    descriptor.app_identity = CurrentAppIdentity();
    descriptor.install_target = CurrentInstallTarget();
  } catch (...) {
    base_directory.clear();
  }
  if (base_directory.empty()) {
    std::lock_guard<std::mutex> lock(mutex_);
    error_message_ = "the platform provides no download directory";
    error_code_ = "permission";
    return false;
  }

  const AssetCachePaths cache_paths = ComputeAssetCachePaths(base_directory, descriptor);
  std::string dir_error;
  if (!EnsureAssetCacheDirectories(cache_paths, &dir_error)) {
    std::lock_guard<std::mutex> lock(mutex_);
    error_message_ = dir_error.empty() ? "cannot create update cache directory" : dir_error;
    error_code_ = "permission";
    return false;
  }

  // Acquire per-application cross-process lock so only one instance updates at a time.
  std::unique_ptr<FileLock> app_lock;
  std::string lock_error;
  const FileLockStatus lock_status =
      TryAcquireFileLock(cache_paths.app_lock_path, /*exclusive=*/true, &app_lock, &lock_error);
  if (lock_status == FileLockStatus::kBusy) {
    std::lock_guard<std::mutex> lock(mutex_);
    error_message_ = "another instance of this application is already updating";
    error_code_ = "busy";
    return false;
  }
  if (lock_status != FileLockStatus::kAcquired) {
    std::lock_guard<std::mutex> lock(mutex_);
    error_message_ = lock_error.empty() ? "cannot lock update cache" : lock_error;
    error_code_ = "permission";
    return false;
  }

  auto progress = [this](int64_t received, int64_t total) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (cancel_requested_) {
      return false;
    }
    download_progress_ =
        total > 0 ? static_cast<double>(received) / static_cast<double>(total) : -1.0;
    return true;
  };

  HttpResult response;
  try {
    response = PerformPackageDownload(url, cache_paths.part_path, progress);
  } catch (...) {
    response.ok = false;
    response.error = "the download failed unexpectedly";
    response.error_code = "network";
  }
  if (!response.ok) {
    std::error_code rm_ec;
    std::filesystem::remove(std::filesystem::u8path(cache_paths.part_path), rm_ec);
    std::lock_guard<std::mutex> lock(mutex_);
    download_progress_ = 0.0;
    error_message_ = response.error.empty() ? "the download failed" : response.error;
    error_code_ = response.error_code.empty() ? "network" : response.error_code;
    return false;
  }

  bool verified = false;
  try {
    verified = VerifyFileSignature(public_key, signature, cache_paths.part_path);
  } catch (...) {
    verified = false;
  }
  if (!verified) {
    std::error_code rm_ec;
    std::filesystem::remove(std::filesystem::u8path(cache_paths.part_path), rm_ec);
    std::lock_guard<std::mutex> lock(mutex_);
    download_progress_ = 0.0;
    error_message_ = "the downloaded update does not match its signature";
    error_code_ = "signature";
    return false;
  }

  std::string sha512;
  int64_t actual_size = 0;
  if (!ComputeFileSha512Hex(cache_paths.part_path, &sha512, &actual_size)) {
    std::error_code rm_ec;
    std::filesystem::remove(std::filesystem::u8path(cache_paths.part_path), rm_ec);
    std::lock_guard<std::mutex> lock(mutex_);
    download_progress_ = 0.0;
    error_message_ = "cannot hash the downloaded update package";
    error_code_ = "permission";
    return false;
  }

  std::string stage_error;
  if (!StageVerifiedPartFile(cache_paths.part_path, cache_paths.package_path, sha512, actual_size,
                             &stage_error)) {
    std::error_code rm_ec;
    std::filesystem::remove(std::filesystem::u8path(cache_paths.part_path), rm_ec);
    std::lock_guard<std::mutex> lock(mutex_);
    download_progress_ = 0.0;
    error_message_ = stage_error.empty() ? "cannot stage verified update package" : stage_error;
    error_code_ = "permission";
    return false;
  }

  auto staged = std::make_unique<StagedState>();
  staged->record.app_identity = descriptor.app_identity;
  staged->record.install_target = descriptor.install_target;
  staged->record.version = descriptor.version;
  staged->record.channel = descriptor.channel;
  staged->record.distribution = descriptor.distribution;
  staged->record.format = descriptor.format;
  staged->record.download_url = descriptor.download_url;
  staged->record.signature = descriptor.signature;
  staged->record.public_key = public_key;
  staged->record.file_name = descriptor.file_name;
  staged->record.size = actual_size;
  staged->record.sha512 = sha512;
  staged->record.package_path = cache_paths.package_path;
  staged->record.metadata_path = cache_paths.metadata_path;
  staged->record.asset_lock_path = cache_paths.asset_lock_path;
  staged->record.app_lock_path = cache_paths.app_lock_path;

  std::string meta_error;
  if (!WriteStagedUpdateMetadata(staged->record, &meta_error)) {
    std::lock_guard<std::mutex> lock(mutex_);
    download_progress_ = 0.0;
    error_message_ = meta_error.empty() ? "cannot write staged update metadata" : meta_error;
    error_code_ = "permission";
    return false;
  }

  // Hold a shared lock on this staged asset so concurrent cleanup from another instance
  // cannot delete it while this process still holds it ready for installation.
  std::string asset_lock_error;
  if (TryAcquireFileLock(cache_paths.asset_lock_path, /*exclusive=*/false, &staged->asset_lock,
                         &asset_lock_error) != FileLockStatus::kAcquired) {
    std::lock_guard<std::mutex> lock(mutex_);
    download_progress_ = 0.0;
    error_message_ =
        asset_lock_error.empty() ? "cannot protect staged update package" : asset_lock_error;
    error_code_ = "permission";
    return false;
  }

  // Prune old unlocked asset directories belonging to this application only.
  PruneUnusedAssets(cache_paths.app_dir, cache_paths.asset_key);

  std::lock_guard<std::mutex> lock(mutex_);
  update_downloaded_ = true;
  downloaded_path_ = cache_paths.package_path;
  staged_state_ = std::move(staged);
  download_progress_ = 1.0;
  return true;
}

double Updater::GetDownloadProgress() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return download_progress_;
}

void Updater::CancelDownload() {
  std::lock_guard<std::mutex> lock(mutex_);
  cancel_requested_ = true;
}

bool Updater::IsUpdateDownloaded() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return update_downloaded_;
}

bool Updater::InstallUpdate() {
  StagedUpdateRecord staged_record;
  std::string current_public_key;
  std::string current_signature;
  std::string format;
  std::string version;
  std::string installer_arguments;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (action_running_) {
      error_message_ = kBusy;
      error_code_ = "busy";
      return false;
    }
    if (!update_downloaded_ || !staged_state_) {
      error_message_ = "there is no downloaded update to install";
      error_code_ = "no-update";
      return false;
    }
    if (!SystemSupportsInstall()) {
      error_message_ = kUnsupported;
      error_code_ = "unsupported-platform";
      return false;
    }
    error_message_.clear();
    error_code_.clear();
    staged_record = staged_state_->record;
    current_public_key = public_key_;
    current_signature = update_signature_;
    format = update_format_;
    version = update_version_;
    installer_arguments = update_installer_arguments_;
    action_running_ = true;
  }
  ActionScope scope(mutex_, action_running_);

  // Acquire the per-application cross-process lock before pre-install verification and handoff.
  std::unique_ptr<FileLock> app_lock;
  std::string lock_error;
  const FileLockStatus lock_status =
      TryAcquireFileLock(staged_record.app_lock_path, /*exclusive=*/true, &app_lock, &lock_error);
  if (lock_status == FileLockStatus::kBusy) {
    std::lock_guard<std::mutex> lock(mutex_);
    error_message_ = "another instance of this application is already updating";
    error_code_ = "busy";
    return false;
  }
  if (lock_status != FileLockStatus::kAcquired) {
    std::lock_guard<std::mutex> lock(mutex_);
    error_message_ = lock_error.empty() ? "cannot lock update cache" : lock_error;
    error_code_ = "permission";
    return false;
  }

  std::string verify_error;
  std::string verify_code;
  if (!VerifyStagedUpdateForInstall(staged_record, current_public_key, current_signature, format,
                                    version, &verify_error, &verify_code)) {
    std::lock_guard<std::mutex> lock(mutex_);
    update_downloaded_ = false;
    downloaded_path_.clear();
    staged_state_.reset();
    download_progress_ = 0.0;
    error_message_ = verify_error.empty() ? "staged update verification failed" : verify_error;
    error_code_ = verify_code.empty() ? "signature" : verify_code;
    return false;
  }

  std::string error;
  std::string error_code;
  bool installed = false;
  try {
    installed = PerformPackageInstall(staged_record.package_path, format, installer_arguments,
                                      &error, &error_code);
  } catch (...) {
    installed = false;
    error = "the installer failed unexpectedly";
    error_code = "installer";
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (!installed) {
    error_message_ = error.empty() ? "the installer could not be started" : error;
    error_code_ = error_code.empty() ? "installer" : error_code;
    return false;
  }
  return true;
}

bool Updater::OpenUpdateStore() {
  std::string distribution;
  std::string platform;
  std::string host_app_id;
  std::string host_url;
  std::string release_app_id;
  std::string release_url;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (action_running_) {
      error_message_ = kBusy;
      error_code_ = "busy";
      return false;
    }
    if (!update_available_ || update_action_ != "open-store") {
      error_message_ = "there is no store update to open";
      error_code_ = "no-update";
      return false;
    }
    error_message_.clear();
    error_code_.clear();
    distribution = update_distribution_;
    platform = update_platform_.empty() ? SystemName() : update_platform_;
    host_app_id = store_app_id_;
    host_url = store_url_;
    release_app_id = update_store_app_id_;
    release_url = update_store_url_;
    action_running_ = true;
  }
  ActionScope scope(mutex_, action_running_);

  const StoreTarget target = ResolveStoreTarget(distribution, platform, host_app_id, host_url,
                                                release_app_id, release_url);
  if (!target.valid) {
    std::lock_guard<std::mutex> lock(mutex_);
    error_message_ = target.error.empty() ? "invalid store target" : target.error;
    error_code_ = "invalid-store-target";
    return false;
  }

  std::string error;
  std::string error_code;
  bool opened = false;
  if (!target.native_url.empty()) {
    try {
      opened = OpenStoreTargetUrl(target.native_url, &error, &error_code);
    } catch (...) {
      opened = false;
      error = "failed to open store url";
      error_code = "store-open";
    }
  }
  if (!opened && !target.fallback_url.empty() && target.fallback_url != target.native_url) {
    error.clear();
    error_code.clear();
    try {
      opened = OpenStoreTargetUrl(target.fallback_url, &error, &error_code);
    } catch (...) {
      opened = false;
      error = "failed to open store url";
      error_code = "store-open";
    }
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (!opened) {
    error_message_ = error.empty() ? "could not open the store page" : error;
    error_code_ = error_code.empty() ? "store-open" : error_code;
    return false;
  }
  return true;
}

std::string Updater::GetErrorMessage() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return error_message_;
}

std::string Updater::GetErrorCode() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return error_code_;
}

}  // namespace dazzle_updater
