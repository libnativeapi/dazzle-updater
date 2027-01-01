#include "updater.h"

#include "ed25519.h"
#include "foundation/apple_store.h"
#include "foundation/http.h"
#include "foundation/system.h"
#include "store_target.h"
#include "update_cache.h"
#include "update_source.h"
#include "version.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>

namespace dazzle_updater {
namespace {

constexpr const char* kAppleAuto = "apple-auto";
constexpr const char* kBusy = "another operation is in progress";
constexpr const char* kUnsupported = "not supported on this platform";
constexpr const char* kDefaultSource = "release-index";
#ifdef DAZZLE_STORE_ONLY
constexpr bool kStoreOnly = true;
#else
constexpr bool kStoreOnly = false;
#endif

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

#ifndef DAZZLE_STORE_ONLY
struct LastInstallState {
  std::string status = "none";
  std::string from_version;
  std::string target_version;
  std::string error_code;
  std::string error_message;
  bool recorded_in_this_process = false;
  bool verified_in_this_process = false;
};

std::mutex& LastInstallMutex() {
  static std::mutex mutex;
  return mutex;
}

std::mutex& VerifyLastInstallMutex() {
  static std::mutex mutex;
  return mutex;
}

LastInstallState& SharedLastInstallState() {
  static LastInstallState state;
  return state;
}

std::optional<Version> ParseNumericBuildMetadata(const std::string& version) {
  const size_t plus = version.find('+');
  if (plus == std::string::npos) {
    return std::nullopt;
  }
  const size_t end = version.find_last_not_of(" \t\n\r\f\v");
  if (end == std::string::npos || end <= plus) {
    return std::nullopt;
  }
  const std::string build = version.substr(plus + 1, end - plus);
  Version parsed;
  if (build.find_first_not_of("0123456789.") != std::string::npos ||
      !Version::Parse(build, &parsed)) {
    return std::nullopt;
  }
  return parsed;
}

bool IsTargetVersionInstalled(const std::string& running_version,
                              const std::string& from_version,
                              const std::string& target_version) {
  if (running_version.empty() || target_version.empty()) {
    return false;
  }
  Version running_parsed;
  Version target_parsed;
  if (!Version::Parse(running_version, &running_parsed) ||
      !Version::Parse(target_version, &target_parsed)) {
    return false;
  }
  const int cmp = running_parsed.CompareTo(target_parsed);
  if (cmp > 0) {
    return true;
  }
  if (cmp < 0) {
    return false;
  }
  // Same marketing/pre-release version: if the target differed from the original only in
  // build metadata (e.g. 1.0.0+25 -> 1.0.0+26), require the running build metadata to
  // reach or match the target so the old build never falsely confirms installation.
  Version from_parsed;
  if (target_version.find('+') != std::string::npos && !from_version.empty() &&
      Version::Parse(from_version, &from_parsed) && from_parsed.CompareTo(target_parsed) == 0) {
    const auto target_build = ParseNumericBuildMetadata(target_version);
    const auto running_build = ParseNumericBuildMetadata(running_version);
    if (target_build.has_value()) {
      return running_build.has_value() && running_build->CompareTo(*target_build) >= 0;
    }
    return running_version == target_version;
  }
  return true;
}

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
#endif

}  // namespace

struct Updater::StagedState {
#ifndef DAZZLE_STORE_ONLY
  StagedUpdateRecord record;
  std::unique_ptr<FileLock> asset_lock;
#endif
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
  update_apple_target_.clear();
  update_store_app_id_.clear();
  update_store_url_.clear();
  update_size_ = 0;
  update_downloaded_ = false;
  downloaded_path_.clear();
  staged_state_.reset();
  download_progress_ = 0.0;
  downloaded_bytes_ = 0;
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

void Updater::SetTestFlightBuildComparisonEnabled(bool enabled) {
  std::lock_guard<std::mutex> lock(mutex_);
  test_flight_build_comparison_enabled_ = enabled;
}

bool Updater::IsTestFlightBuildComparisonEnabled() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return test_flight_build_comparison_enabled_;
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
  if (distribution_ == kAppleAuto && !action_running_ && update_apple_target_.empty()) {
    ClearResultLocked();  // A result from an explicit check has no verified store target.
  }
}

std::string Updater::GetDistribution() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return NormalizeDistribution(distribution_);
}

std::string Updater::GetResolvedDistribution() const {
  const auto mode = GetDistribution();
  if (mode == kAppleAuto) {
    return CachedAppleStore();
  }
  return IsValidDistribution(mode) ? mode : "";
}

std::string Updater::ResolveDistribution() const {
  const auto mode = GetDistribution();
  if (mode == kAppleAuto) {
    return ResolveAppleStore();
  }
  return IsValidDistribution(mode) ? mode : "";
}

void Updater::SetTestFlightInviteCode(const std::string& code) {
  std::lock_guard<std::mutex> lock(mutex_);
  test_flight_invite_code_ = code;
}

std::string Updater::GetTestFlightInviteCode() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return test_flight_invite_code_;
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
  std::string app_id;
  std::string invite_code;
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
    if (distribution == kAppleAuto) {
      app_id = store_app_id_;
      invite_code = test_flight_invite_code_;
    } else if (!IsValidDistribution(distribution) ||
               (kStoreOnly && distribution != "appstore" && distribution != "testflight")) {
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
      query.compare_testflight_builds = test_flight_build_comparison_enabled_;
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

  // Verification may block. Keep it outside the updater lock and ahead of every
  // source, including sources that might otherwise default to standalone.
  std::string apple_target;
  if (query.distribution == kAppleAuto) {
    query.distribution = ResolveAppleStore();
    if (query.distribution.empty()) {
      std::lock_guard<std::mutex> lock(mutex_);
      error_message_ = "could not verify the application's Apple store distribution";
      error_code_ = "unknown-distribution";
      return false;
    }
    apple_target = query.distribution == "appstore" ? app_id : invite_code;
    if (!ResolveStoreTarget(query.distribution, query.platform, apple_target, "", "", "").valid) {
      std::lock_guard<std::mutex> lock(mutex_);
      error_message_ = "missing or invalid host target for " + query.distribution;
      error_code_ = "invalid-store-target";
      return false;
    }
    query.automatic_apple_store = true;
  }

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
  if (distribution_ == kAppleAuto && !query.automatic_apple_store) {
    error_message_ = "the distribution changed during the update check";
    error_code_ = "invalid-distribution";
    return false;
  }
  if (found) {
    const bool is_store = kStoreOnly || IsStoreDistribution(query.distribution);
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
      update_apple_target_ = apple_target;
      if (apple_target.empty()) {
        update_store_app_id_ = release.store_app_id;
        update_store_url_ = release.store_url;
      }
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
  const auto& id = update_apple_target_.empty() ? store_app_id_ : update_apple_target_;
  const StoreTarget target = ResolveStoreTarget(update_distribution_, update_platform_, id,
                                                store_url_, update_store_app_id_, update_store_url_);
  return target.valid ? target.display_url : std::string();
}

#ifndef DAZZLE_STORE_ONLY
namespace {

bool IsRecoverableDownloadError(const HttpResult& response) {
  if (response.error_code != "network") {
    return false;
  }
  if (response.status_code == 0 || response.truncated_transfer) {
    return true;
  }
  return response.status_code == 408 || response.status_code == 429 ||
         (response.status_code >= 500 && response.status_code < 600);
}

int64_t RegularFileSize(const std::string& path) {
  std::error_code ec;
  const auto p = std::filesystem::u8path(path);
  if (!std::filesystem::is_regular_file(p, ec)) {
    return 0;
  }
  const auto size = std::filesystem::file_size(p, ec);
  if (ec || size > static_cast<uintmax_t>(INT64_MAX)) {
    return 0;
  }
  return static_cast<int64_t>(size);
}

}  // namespace
#endif

bool Updater::DownloadUpdate() {
#ifdef DAZZLE_STORE_ONLY
  std::lock_guard<std::mutex> lock(mutex_);
  error_message_ = action_running_ ? kBusy : "package downloads are disabled in store builds";
  error_code_ = action_running_ ? "busy" : "no-update";
  return false;
#else
  std::string url;
  std::string signature;
  std::string public_key;
  int64_t announced_size = 0;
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
    if (distribution_ == kAppleAuto || update_action_ != "install") {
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
    downloaded_bytes_ = 0;
    cancel_requested_ = false;
    error_message_.clear();
    error_code_.clear();
    url = update_download_url_;
    signature = update_signature_;
    public_key = public_key_;
    announced_size = update_size_;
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

  // Clean expired partial files from previous runs before inspecting resumable state.
  PruneExpiredPartialFiles(cache_paths.app_dir, cache_paths.asset_key,
                           EffectivePartialMaxAgeSeconds());

  auto wait_backoff = [this](int delay_ms) {
    if (delay_ms <= 0) {
      std::lock_guard<std::mutex> lock(mutex_);
      return !cancel_requested_;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
    for (;;) {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cancel_requested_) {
          return false;
        }
      }
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        return true;
      }
      const auto remaining =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
      std::this_thread::sleep_for(
          remaining < std::chrono::milliseconds(20) ? remaining : std::chrono::milliseconds(20));
    }
  };

  auto progress = [this](int64_t received, int64_t total) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (cancel_requested_) {
      return false;
    }
    downloaded_bytes_ = received > 0 ? received : 0;
    download_progress_ =
        total > 0 ? static_cast<double>(received) / static_cast<double>(total) : -1.0;
    return true;
  };

  const int max_retries = EffectiveMaxDownloadRetries();
  const int retry_base_delay_ms = EffectiveRetryBaseDelayMs();
  DownloadTransferStats transfer_stats;
  std::string sha512;
  int64_t actual_size = 0;
  bool verified = false;
  bool restarted_from_zero = false;
  int network_retry = 0;

  for (;;) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (cancel_requested_) {
        RemovePartialDownloadFiles(cache_paths.part_path, cache_paths.part_meta_path);
        RecordLastDownloadTransferStats(transfer_stats);
        download_progress_ = 0.0;
        downloaded_bytes_ = 0;
        error_message_ = "the transfer was cancelled";
        error_code_ = "cancelled";
        return false;
      }
    }

    PartialDownloadMetadata meta;
    const bool has_meta = ReadPartialDownloadMetadata(cache_paths.part_meta_path, &meta);
    int64_t existing_part_size = RegularFileSize(cache_paths.part_path);
    bool can_resume = existing_part_size > 0 && has_meta && meta.url == url &&
                      meta.signature == signature && !SelectResumeValidator(meta).empty();

    // If a complete .part file is already on disk from an interrupted previous run, verify
    // it before hitting the network again.
    if (can_resume && meta.total_size > 0 && existing_part_size == meta.total_size) {
      if (VerifyFileSignatureAndHash(public_key, signature, cache_paths.part_path, &sha512,
                                     &actual_size)) {
        transfer_stats.resumed = true;
        transfer_stats.file_size = actual_size;
        verified = true;
        break;
      }
      RemovePartialDownloadFiles(cache_paths.part_path, cache_paths.part_meta_path);
      existing_part_size = 0;
      can_resume = false;
    } else if (!can_resume && existing_part_size > 0) {
      RemovePartialDownloadFiles(cache_paths.part_path, cache_paths.part_meta_path);
      existing_part_size = 0;
    }

    const int64_t expected_total = announced_size > 0 ? announced_size : meta.total_size;
    std::string disk_error;
    if (!CheckDownloadDiskSpace(cache_paths.asset_dir, expected_total,
                                can_resume ? existing_part_size : 0, &disk_error)) {
      RecordLastDownloadTransferStats(transfer_stats);
      std::lock_guard<std::mutex> lock(mutex_);
      download_progress_ = 0.0;
      error_message_ = disk_error.empty() ? "insufficient disk space" : disk_error;
      error_code_ = "disk-space";
      return false;
    }

    HttpRequestOptions request_options;
    request_options.preserve_partial_on_error = true;
    if (can_resume) {
      request_options.resume_from = existing_part_size;
      request_options.if_range = SelectResumeValidator(meta);
    }

    HttpResult response;
    try {
      response = PerformPackageDownload(url, cache_paths.part_path, progress, request_options);
    } catch (...) {
      response.ok = false;
      response.error = "the download failed unexpectedly";
      response.error_code = "network";
    }
    transfer_stats.bytes_transferred += response.bytes_transferred;
    transfer_stats.attempts += 1;
    if (response.resumed) {
      transfer_stats.resumed = true;
    }

    if (response.ok) {
      if (response.resumed && !DoesResponseMatchResumeValidator(meta, response)) {
        RemovePartialDownloadFiles(cache_paths.part_path, cache_paths.part_meta_path);
        if (!restarted_from_zero) {
          restarted_from_zero = true;
          transfer_stats.resumed = false;
          continue;
        }
        RecordLastDownloadTransferStats(transfer_stats);
        std::lock_guard<std::mutex> lock(mutex_);
        download_progress_ = 0.0;
        error_message_ = "the remote update package changed during resumption";
        error_code_ = "network";
        return false;
      }

      try {
        verified = VerifyFileSignatureAndHash(public_key, signature, cache_paths.part_path, &sha512,
                                              &actual_size);
      } catch (...) {
        verified = false;
      }
      if (!verified) {
        RemovePartialDownloadFiles(cache_paths.part_path, cache_paths.part_meta_path);
        RecordLastDownloadTransferStats(transfer_stats);
        std::lock_guard<std::mutex> lock(mutex_);
        download_progress_ = 0.0;
        downloaded_bytes_ = 0;
        error_message_ = "the downloaded update does not match its signature";
        error_code_ = "signature";
        return false;
      }
      transfer_stats.file_size = actual_size;
      break;
    }

    // Cancellation stops immediately and discards partial files.
    if (response.error_code == "cancelled") {
      RemovePartialDownloadFiles(cache_paths.part_path, cache_paths.part_meta_path);
      RecordLastDownloadTransferStats(transfer_stats);
      std::lock_guard<std::mutex> lock(mutex_);
      download_progress_ = 0.0;
      downloaded_bytes_ = 0;
      error_message_ = response.error.empty() ? "the transfer was cancelled" : response.error;
      error_code_ = "cancelled";
      return false;
    }

    // Disk-space and permission errors are not retried.
    if (response.error_code == "disk-space" || response.error_code == "permission") {
      RecordLastDownloadTransferStats(transfer_stats);
      std::lock_guard<std::mutex> lock(mutex_);
      download_progress_ = 0.0;
      error_message_ = response.error.empty() ? "the download could not be written" : response.error;
      error_code_ = response.error_code;
      return false;
    }

    // HTTP 416 on a ranged request: check if .part is already complete, else restart from 0.
    if (response.status_code == 416 && request_options.resume_from > 0) {
      if (VerifyFileSignatureAndHash(public_key, signature, cache_paths.part_path, &sha512,
                                     &actual_size)) {
        transfer_stats.resumed = true;
        transfer_stats.file_size = actual_size;
        verified = true;
        break;
      }
      RemovePartialDownloadFiles(cache_paths.part_path, cache_paths.part_meta_path);
      if (!restarted_from_zero) {
        restarted_from_zero = true;
        transfer_stats.resumed = false;
        continue;
      }
    }

    // Persist resumable metadata only when the server explicitly supports Range and gave
    // a strong validator; otherwise discard partial bytes so we never resume unsafely.
    const int64_t current_part_size = RegularFileSize(cache_paths.part_path);
    if (current_part_size > 0 && response.accept_ranges_bytes &&
        (IsStrongETag(response.etag) || !response.last_modified.empty())) {
      PartialDownloadMetadata next_meta;
      next_meta.url = url;
      next_meta.signature = signature;
      next_meta.etag = response.etag;
      next_meta.last_modified = response.last_modified;
      next_meta.accept_ranges_bytes = true;
      next_meta.total_size =
          response.total_size > 0 ? response.total_size
                                  : (has_meta ? meta.total_size : announced_size);
      next_meta.updated_at_epoch_sec = CurrentEpochSeconds();
      WritePartialDownloadMetadata(cache_paths.part_meta_path, next_meta);
    } else if (response.status_code == 200 || response.status_code == 206) {
      // Server responded 200/206 without Range+validator support -> do not keep partial file.
      RemovePartialDownloadFiles(cache_paths.part_path, cache_paths.part_meta_path);
    }

    if (!IsRecoverableDownloadError(response) || network_retry >= max_retries) {
      RecordLastDownloadTransferStats(transfer_stats);
      std::lock_guard<std::mutex> lock(mutex_);
      download_progress_ = 0.0;
      error_message_ = response.error.empty() ? "the download failed" : response.error;
      error_code_ = response.error_code.empty() ? "network" : response.error_code;
      return false;
    }

    const int delay_ms = retry_base_delay_ms << network_retry;
    ++network_retry;
    if (!wait_backoff(delay_ms)) {
      RemovePartialDownloadFiles(cache_paths.part_path, cache_paths.part_meta_path);
      RecordLastDownloadTransferStats(transfer_stats);
      std::lock_guard<std::mutex> lock(mutex_);
      download_progress_ = 0.0;
      downloaded_bytes_ = 0;
      error_message_ = "the transfer was cancelled";
      error_code_ = "cancelled";
      return false;
    }
  }

  std::string stage_error;
  if (!StageVerifiedPartFile(cache_paths.part_path, cache_paths.package_path, sha512, actual_size,
                             &stage_error)) {
    RemovePartialDownloadFiles(cache_paths.part_path, cache_paths.part_meta_path);
    RecordLastDownloadTransferStats(transfer_stats);
    std::lock_guard<std::mutex> lock(mutex_);
    download_progress_ = 0.0;
    error_message_ = stage_error.empty() ? "cannot stage verified update package" : stage_error;
    error_code_ = "permission";
    return false;
  }
  RemovePartialDownloadFiles("", cache_paths.part_meta_path);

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
  staged->record.bytes_transferred = transfer_stats.bytes_transferred;
  staged->record.resumed = transfer_stats.resumed;
  staged->record.attempts = transfer_stats.attempts;
  staged->record.package_path = cache_paths.package_path;
  staged->record.metadata_path = cache_paths.metadata_path;
  staged->record.asset_lock_path = cache_paths.asset_lock_path;
  staged->record.app_lock_path = cache_paths.app_lock_path;

  std::string meta_error;
  if (!WriteStagedUpdateMetadata(staged->record, &meta_error)) {
    RecordLastDownloadTransferStats(transfer_stats);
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
    RecordLastDownloadTransferStats(transfer_stats);
    std::lock_guard<std::mutex> lock(mutex_);
    download_progress_ = 0.0;
    error_message_ =
        asset_lock_error.empty() ? "cannot protect staged update package" : asset_lock_error;
    error_code_ = "permission";
    return false;
  }

  // Prune old unlocked asset directories belonging to this application only.
  PruneUnusedAssets(cache_paths.app_dir, cache_paths.asset_key);
  RecordLastDownloadTransferStats(transfer_stats);

  std::lock_guard<std::mutex> lock(mutex_);
  update_downloaded_ = true;
  downloaded_path_ = cache_paths.package_path;
  staged_state_ = std::move(staged);
  downloaded_bytes_ = actual_size;
  download_progress_ = 1.0;
  return true;
#endif
}

double Updater::GetDownloadProgress() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return download_progress_;
}

int64_t Updater::GetDownloadedBytes() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return downloaded_bytes_;
}

void Updater::CancelDownload() {
  std::lock_guard<std::mutex> lock(mutex_);
  cancel_requested_ = true;
}

bool Updater::IsUpdateDownloaded() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return distribution_ != kAppleAuto && update_downloaded_;
}

bool Updater::InstallUpdate() {
#ifdef DAZZLE_STORE_ONLY
  std::lock_guard<std::mutex> lock(mutex_);
  error_message_ = action_running_ ? kBusy : "installation is disabled in store builds";
  error_code_ = action_running_ ? "busy" : "no-update";
  return false;
#else
  StagedUpdateRecord staged_record;
  std::string current_public_key;
  std::string current_signature;
  std::string format;
  std::string version;
  std::string from_version;
  std::string installer_arguments;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (action_running_) {
      error_message_ = kBusy;
      error_code_ = "busy";
      return false;
    }
    if (distribution_ == kAppleAuto || !update_downloaded_ || !staged_state_) {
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
    if (!current_version_.empty()) {
      from_version = current_version_;
    } else {
      try {
        from_version = AppVersionFromPlatform();
      } catch (...) {
        from_version.clear();
      }
    }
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

  const std::string cache_base = CurrentCacheBaseDirectory();
  const AppCachePaths app_paths = ComputeAppCachePaths(cache_base, staged_record.app_identity);
  auto record_handoff = [&](const std::string& status, const std::string& err_code,
                            const std::string& err_msg) {
    InstallHandoffRecord record;
    record.app_identity = staged_record.app_identity;
    record.install_target = staged_record.install_target;
    record.from_version = from_version;
    record.target_version = version;
    record.format = format;
    record.status = status;
    record.error_code = err_code;
    record.error_message = err_msg;
    record.updated_at_epoch_sec = CurrentEpochSeconds();
    std::string write_error;
    WriteInstallHandoffRecord(app_paths.install_handoff_path, record, &write_error);

    std::lock_guard<std::mutex> state_lock(LastInstallMutex());
    LastInstallState& state = SharedLastInstallState();
    state.status = status;
    state.from_version = from_version;
    state.target_version = version;
    state.error_code = err_code;
    state.error_message = err_msg;
    state.recorded_in_this_process = true;
    state.verified_in_this_process = false;
  };

  std::string verify_error;
  std::string verify_code;
  if (!VerifyStagedUpdateForInstall(staged_record, current_public_key, current_signature, format,
                                    version, &verify_error, &verify_code)) {
    const std::string final_code = verify_code.empty() ? "signature" : verify_code;
    const std::string final_msg =
        verify_error.empty() ? "staged update verification failed" : verify_error;
    record_handoff("handoff-failed", final_code, final_msg);
    std::lock_guard<std::mutex> lock(mutex_);
    update_downloaded_ = false;
    downloaded_path_.clear();
    staged_state_.reset();
    download_progress_ = 0.0;
    error_message_ = final_msg;
    error_code_ = final_code;
    return false;
  }

  // Persist "pending" before launching the installer so fast external installers cannot
  // race ahead of the handoff record.
  record_handoff("pending", "", "");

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

  if (!installed) {
    const std::string final_code = error_code.empty() ? "installer" : error_code;
    const std::string final_msg =
        error.empty() ? "the installer could not be started" : error;
    record_handoff("handoff-failed", final_code, final_msg);
    std::lock_guard<std::mutex> lock(mutex_);
    error_message_ = final_msg;
    error_code_ = final_code;
    return false;
  }
  return true;
#endif
}

std::string Updater::VerifyLastInstall() {
#ifdef DAZZLE_STORE_ONLY
  return "none";
#else
  std::lock_guard<std::mutex> verify_lock(VerifyLastInstallMutex());
  {
    std::lock_guard<std::mutex> state_lock(LastInstallMutex());
    const LastInstallState& state = SharedLastInstallState();
    if (state.recorded_in_this_process || state.verified_in_this_process) {
      return state.status;
    }
  }

  const std::string running_version = GetCurrentVersion();
  const std::string cache_base = CurrentCacheBaseDirectory();
  const std::string app_identity = CurrentAppIdentity();
  if (cache_base.empty()) {
    std::lock_guard<std::mutex> state_lock(LastInstallMutex());
    LastInstallState& state = SharedLastInstallState();
    state = LastInstallState{};
    state.verified_in_this_process = true;
    return state.status;
  }

  const AppCachePaths app_paths = ComputeAppCachePaths(cache_base, app_identity);
  std::unique_ptr<FileLock> app_lock;
  std::string lock_error;
  // Serialize with any concurrent installer handoff for the same application.
  const FileLockStatus lock_status =
      TryAcquireFileLock(app_paths.app_lock_path, /*exclusive=*/true, &app_lock, &lock_error);
  if (lock_status == FileLockStatus::kBusy) {
    return "pending";
  }

  InstallHandoffRecord record;
  if (!ReadInstallHandoffRecord(app_paths.install_handoff_path, &record) ||
      (!record.app_identity.empty() && record.app_identity != app_identity)) {
    std::lock_guard<std::mutex> state_lock(LastInstallMutex());
    LastInstallState& state = SharedLastInstallState();
    state = LastInstallState{};
    state.verified_in_this_process = true;
    return state.status;
  }

  LastInstallState evaluated;
  evaluated.from_version = record.from_version;
  evaluated.target_version = record.target_version;
  evaluated.verified_in_this_process = true;

  if (record.status == "handoff-failed") {
    evaluated.status = "handoff-failed";
    evaluated.error_code = record.error_code;
    evaluated.error_message = record.error_message;
  } else if (record.status == "pending") {
    if (IsTargetVersionInstalled(running_version, record.from_version, record.target_version)) {
      evaluated.status = "confirmed";
    } else {
      evaluated.status = "unknown";
    }
  } else {
    evaluated.status = "unknown";
  }

  // Consume the persisted handoff record so subsequent launches do not report it again.
  RemoveInstallHandoffRecord(app_paths.install_handoff_path);

  std::lock_guard<std::mutex> state_lock(LastInstallMutex());
  SharedLastInstallState() = evaluated;
  return evaluated.status;
#endif
}

std::string Updater::GetLastInstallStatus() const {
#ifdef DAZZLE_STORE_ONLY
  return "none";
#else
  std::lock_guard<std::mutex> state_lock(LastInstallMutex());
  return SharedLastInstallState().status;
#endif
}

std::string Updater::GetLastInstallFromVersion() const {
#ifdef DAZZLE_STORE_ONLY
  return "";
#else
  std::lock_guard<std::mutex> state_lock(LastInstallMutex());
  return SharedLastInstallState().from_version;
#endif
}

std::string Updater::GetLastInstallTargetVersion() const {
#ifdef DAZZLE_STORE_ONLY
  return "";
#else
  std::lock_guard<std::mutex> state_lock(LastInstallMutex());
  return SharedLastInstallState().target_version;
#endif
}

std::string Updater::GetLastInstallErrorCode() const {
#ifdef DAZZLE_STORE_ONLY
  return "";
#else
  std::lock_guard<std::mutex> state_lock(LastInstallMutex());
  return SharedLastInstallState().error_code;
#endif
}

std::string Updater::GetLastInstallErrorMessage() const {
#ifdef DAZZLE_STORE_ONLY
  return "";
#else
  std::lock_guard<std::mutex> state_lock(LastInstallMutex());
  return SharedLastInstallState().error_message;
#endif
}

#ifndef DAZZLE_STORE_ONLY
void ResetLastInstallStateForTesting() {
  std::lock_guard<std::mutex> state_lock(LastInstallMutex());
  SharedLastInstallState() = LastInstallState{};
}
#endif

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
    if (!update_available_ || update_action_ != "open-store" ||
        (distribution_ == kAppleAuto && update_apple_target_.empty())) {
      error_message_ = "there is no store update to open";
      error_code_ = "no-update";
      return false;
    }
    error_message_.clear();
    error_code_.clear();
    distribution = update_distribution_;
    platform = update_platform_.empty() ? SystemName() : update_platform_;
    host_app_id = update_apple_target_.empty() ? store_app_id_ : update_apple_target_;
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
