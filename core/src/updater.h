#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace dazzle_updater {

/**
 * @brief The application's software updater.
 *
 * Updater finds a new version through a data source, downloads and verifies it, and
 * starts the platform installer. It draws no UI and knows no data format: source
 * modules read the release index and, later, the Sparkle appcast, and Updater picks one
 * by name with SetSource().
 *
 * The three actions CheckForUpdates(), DownloadUpdate() and InstallUpdate() block: they
 * run to completion on the calling thread and report through their return value and the
 * getters below. Call them from a worker thread, not from the UI thread; the results can
 * then be read and shown on the UI thread. GetDownloadProgress() and CancelDownload()
 * may be called from any other thread.
 *
 * All methods are thread-safe, and the three actions are mutually exclusive: while one
 * is running, any call to one of them returns false with the `"busy"` error code.
 * DownloadUpdate() requires a check that found an update and InstallUpdate() requires a
 * verified download. Changing the source, or its configuration, while a check runs does
 * not affect that check. Check and download state stays in memory so a new process checks
 * again, while install handoff records are persisted per application for next-launch
 * verification via VerifyLastInstall().
 *
 * Typical usage:
 * @code
 * dazzle_updater::ReleaseIndexSource::GetInstance().SetUrl("https://example.com/myapp/releases.json");
 *
 * auto& updater = dazzle_updater::Updater::GetInstance();
 * updater.SetPublicKey("pfIShU4dEXqPd5ObYNfDBiQWcXozk7estwzTnF9BamQ=");
 *
 * if (updater.CheckForUpdates() && updater.IsUpdateAvailable()) {
 *   // Show GetUpdateDisplayVersion() and GetUpdateReleaseNotes(), then:
 *   if (updater.DownloadUpdate() && updater.InstallUpdate()) {
 *     // Quit the application so the installer can replace it.
 *   }
 * }
 * @endcode
 */
class Updater {
 public:
  /**
   * @brief Get the singleton instance of Updater.
   *
   * @return Reference to the singleton Updater instance
   */
  static Updater& GetInstance();

  /**
   * @brief Set the data source to check for updates.
   *
   * The source is chosen by its registered name. "release-index" is the default and
   * reads dazzle_updater's own release index; the Sparkle-compatible module, once implemented,
   * registers itself as "appcast".
   *
   * @param name The name of a registered source, e.g. "release-index"; "" restores the
   *   default. An unregistered name is accepted here but makes CheckForUpdates() fail
   *   with the `"invalid-index"` error code.
   */
  void SetSource(const std::string& name);

  /**
   * @brief Get the data source to check for updates.
   *
   * @return The name set with SetSource(), or "release-index" if none has been set.
   */
  std::string GetSource() const;

  /**
   * @brief Set the version of the running application.
   *
   * The source compares it with the versions in the data source. The default comes from
   * the platform: the main bundle's `CFBundleShortVersionString` on macOS and iOS, and
   * the main executable's `ProductVersion` VERSIONINFO on Windows; other platforms have
   * no default.
   *
   * @param version The current version, e.g. "1.4.0"; "" restores the platform default.
   */
  void SetCurrentVersion(const std::string& version);

  /**
   * @brief Get the version of the running application.
   *
   * @return The version set with SetCurrentVersion(), or the platform default, or "" if
   *   there is no default on this platform.
   */
  std::string GetCurrentVersion() const;

  /**
   * @brief Compare numeric build metadata for TestFlight releases of the same version.
   *
   * Pass the build in SetCurrentVersion() and the release index's version, e.g.
   * "1.0.0+9" and "1.0.0+10". Missing or non-numeric builds cannot trigger a
   * same-version update. Other distributions always ignore build metadata.
   *
   * @param enabled Whether to compare TestFlight builds (default false).
   */
  void SetTestFlightBuildComparisonEnabled(bool enabled);

  /** @brief Whether TestFlight build comparison is enabled. */
  bool IsTestFlightBuildComparisonEnabled() const;

  /**
   * @brief Set the public key that installer signatures are verified against.
   *
   * The application ships the Ed25519 public key, Base64 encoded (32 bytes), and the
   * matching private key signs the installers. Verification is mandatory: with no key
   * set, DownloadUpdate() fails.
   *
   * @param public_key The Base64 encoded Ed25519 public key; "" clears it.
   */
  void SetPublicKey(const std::string& public_key);

  /**
   * @brief Get the public key that installer signatures are verified against.
   *
   * @return The key set with SetPublicKey(), or "" if none has been set.
   */
  std::string GetPublicKey() const;

  /**
   * @brief Set the release channel to check.
   *
   * Supported channels are `"stable"` (default), `"beta"`, and `"dev"`. Checks never fall
   * back across channels or downgrade an already-installed higher version.
   *
   * @param channel The release channel, e.g. `"stable"`, `"beta"`, or `"dev"`; `""`
   *   restores `"stable"`. An unsupported value makes CheckForUpdates() fail with the
   *   `"invalid-channel"` error code.
   */
  void SetChannel(const std::string& channel);

  /**
   * @brief Get the release channel to check.
   *
   * @return The channel set with SetChannel(), or `"stable"` if none has been set.
   */
  std::string GetChannel() const;

  /**
   * @brief Set the distribution channel of the running build.
   *
   * Supported distributions are `"standalone"` (default), `"appstore"`, `"msstore"`,
   * `"testflight"` and `"apple-auto"`. Automatic mode uses SetStoreAppId() for the
   * Mac App Store and SetTestFlightInviteCode() for TestFlight. It resolves the
   * running application's distribution before querying, keeping the release channel. Store
   * distributions never download or install standalone packages; they direct the user to
   * the store via OpenUpdateStore().
   *
   * @param distribution The distribution, e.g. `"standalone"`, `"appstore"`, `"msstore"`,
   *   `"testflight"` or `"apple-auto"`; `""` restores `"standalone"`. An unsupported value makes
   *   CheckForUpdates() fail with the `"invalid-distribution"` error code.
   */
  void SetDistribution(const std::string& distribution);

  /**
   * @brief Get the distribution channel of the running build.
   *
   * @return The distribution set with SetDistribution(), or `"standalone"` if none has
   *   been set.
   */
  std::string GetDistribution() const;

  /**
   * @brief Read the concrete distribution without starting or waiting for verification.
   *
   * @return In apple-auto mode, "appstore" or "testflight" after successful resolution,
   *   otherwise "". Explicit distributions are returned directly.
   */
  std::string GetResolvedDistribution() const;

  /**
   * @brief Resolve the distribution without fetching an index, e.g. for a changelog.
   *
   * Optional. CheckForUpdates() does this automatically. May block, so call from a
   * worker thread. Concurrent resolutions share an attempt. Success is cached for
   * this process and failure can be retried. Does not modify the last check result.
   *
   * @return The concrete distribution, or "" if unknown.
   *
   * @note Platform availability:
   * macOS: ✅ (apple-auto verifies the running application's distribution signature)
   * Windows: ⚠️ (explicit distributions only)
   * Linux: ⚠️ (explicit distributions only)
   * iOS: ⚠️ (explicit distributions only)
   * Android: ⚠️ (explicit distributions only)
   * OHOS: ⚠️ (explicit distributions only)
   */
  std::string ResolveDistribution() const;

  /**
   * @brief Set the TestFlight public invitation code for apple-auto mode.
   *
   * @param code The code from the public join link, e.g. "AbCdEf12", or "" to clear.
   */
  void SetTestFlightInviteCode(const std::string& code);

  /** @brief Get the TestFlight invitation code configured for apple-auto mode. */
  std::string GetTestFlightInviteCode() const;

  /**
   * @brief Set the store application identifier for store distributions.
   *
   * Takes precedence over SetStoreUrl() and over any store target in the release index.
   * Examples: `"6448123456"` (App Store numeric ID), `"9NBLGGH4NNS1"` (Microsoft Store
   * product ID), or `"AbCdEf12"` (TestFlight public beta code).
   *
   * @param app_id The store application identifier, or `""` to clear it.
   */
  void SetStoreAppId(const std::string& app_id);

  /**
   * @brief Get the configured store application identifier.
   *
   * @return The identifier set with SetStoreAppId(), or `""` if none has been set.
   */
  std::string GetStoreAppId() const;

  /**
   * @brief Set a trusted store product or testing URL for store distributions.
   *
   * Used when SetStoreAppId() is empty; takes precedence over any store target in the
   * release index. Must use an official store scheme or HTTPS host matching
   * GetDistribution() (for example `https://apps.apple.com/...`,
   * `https://apps.microsoft.com/...`, or `https://testflight.apple.com/...`).
   *
   * @param url The trusted store URL, or `""` to clear it.
   */
  void SetStoreUrl(const std::string& url);

  /**
   * @brief Get the configured store URL.
   *
   * @return The URL set with SetStoreUrl(), or `""` if none has been set.
   */
  std::string GetStoreUrl() const;

  /**
   * @brief Find the newest update offered to this machine.
   *
   * Queries the selected source, then keeps the highest release that applies to this
   * machine and is newer than GetCurrentVersion(). Blocks until the query is done. Each
   * call clears the previous result, including a downloaded installer.
   *
   * @return true if the query completed, with or without an update; false if it failed,
   *   in which case GetErrorMessage() says why.
   *
   * @note Platform availability:
   * macOS: ✅ (NSURLSession)
   * Windows: ✅ (WinHTTP)
   * Linux: ⚠️ (libcurl; builds without libcurl fall back to the default seam and return false)
   * iOS: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   * Android: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   * OHOS: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   */
  bool CheckForUpdates();

  /**
   * @brief Whether the last check found an update.
   *
   * @return true if CheckForUpdates() found a release newer than GetCurrentVersion().
   */
  bool IsUpdateAvailable() const;

  /**
   * @brief The version of the update found by the last check.
   *
   * @return The version used for comparison, e.g. "1.4.0"; "" if IsUpdateAvailable() is
   *   false.
   */
  std::string GetUpdateVersion() const;

  /**
   * @brief The version of the update to show to the user.
   *
   * @return The release's display version, or GetUpdateVersion() when the release does
   *   not set one; "" if IsUpdateAvailable() is false.
   */
  std::string GetUpdateDisplayVersion() const;

  /**
   * @brief The release notes of the update found by the last check.
   *
   * Markdown. A source whose format carries another markup (the Sparkle appcast's HTML)
   * converts it before the release reaches Updater, so there is one format here.
   *
   * @return The release notes; "" if the release has none or IsUpdateAvailable() is
   *   false.
   */
  std::string GetUpdateReleaseNotes() const;

  /**
   * @brief The web address of the full release notes.
   *
   * @return The address, e.g. "https://example.com/myapp/changelog#1.4.0"; "" if the
   *   release has none or IsUpdateAvailable() is false.
   */
  std::string GetUpdateReleaseNotesUrl() const;

  /**
   * @brief The size of the update's installer.
   *
   * @return The installer size in bytes, as announced by the source; 0 if it is unknown,
   *   for store updates, or when IsUpdateAvailable() is false.
   */
  int64_t GetUpdateSize() const;

  /**
   * @brief The release channel of the update found by the last check.
   *
   * @return `"stable"`, `"beta"` or `"dev"`; `""` if IsUpdateAvailable() is false.
   */
  std::string GetUpdateChannel() const;

  /**
   * @brief The distribution of the update found by the last check.
   *
   * @return `"standalone"`, `"appstore"`, `"msstore"` or `"testflight"`; `""` if
   *   IsUpdateAvailable() is false.
   */
  std::string GetUpdateDistribution() const;

  /**
   * @brief The action required to apply the update found by the last check.
   *
   * `"install"` means a signed standalone installer is available through DownloadUpdate()
   * and InstallUpdate(). `"open-store"` means the update is delivered through an app store
   * or TestFlight and should be opened through OpenUpdateStore().
   *
   * @return `"install"`, `"open-store"`, or `""` if IsUpdateAvailable() is false.
   */
  std::string GetUpdateAction() const;

  /**
   * @brief The resolved official store URL for a store update.
   *
   * Resolved with host configuration (SetStoreAppId() / SetStoreUrl()) taking precedence
   * over the release index, and validated against the official store domains for
   * GetUpdateDistribution().
   *
   * @return The validated store URL, or `""` for standalone updates, when no valid store
   *   target is configured, or when IsUpdateAvailable() is false.
   */
  std::string GetUpdateStoreUrl() const;

  /**
   * @brief Download the update found by the last check and verify its signature.
   *
   * Blocks until the installer is in dazzle_updater's cache directory and its Ed25519 signature
   * has been verified against GetPublicKey(). Call CancelDownload() from another thread
   * to stop it. Fails, and deletes the file, when no public key is set, when the release
   * carries no signature, or when the signature does not match.
   *
   * @return true if the installer is downloaded and its signature is valid; false
   *   otherwise, including when the download was cancelled. GetErrorMessage() says why.
   *
   * @note Platform availability:
   * macOS: ✅ (NSURLSession)
   * Windows: ✅ (WinHTTP)
   * Linux: ⚠️ (libcurl; builds without libcurl fall back to the default seam and return false)
   * iOS: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   * Android: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   * OHOS: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   */
  bool DownloadUpdate();

  /**
   * @brief The progress of the download started by DownloadUpdate().
   *
   * May be called from any thread, e.g. from a UI timer while DownloadUpdate() blocks on
   * another thread.
   *
   * @return The downloaded fraction, from 0.0 to 1.0; -1.0 while the total size is
   *   unknown; 0.0 before a download starts. It stays at 1.0 after the download
   *   finished, and a failed download resets it to 0.0.
   */
  double GetDownloadProgress() const;

  /**
   * @brief The number of bytes received so far by DownloadUpdate().
   *
   * May be called from any thread while DownloadUpdate() blocks on another thread.
   * Includes previously resumed bytes on disk, and continues advancing even when the
   * server does not announce Content-Length (GetDownloadProgress() == -1.0).
   *
   * @return The received byte count; 0 before a download starts or after CheckForUpdates()
   *   clears the result.
   */
  int64_t GetDownloadedBytes() const;

  /**
   * @brief Stop the download started by DownloadUpdate().
   *
   * May be called from any thread. DownloadUpdate() then returns false with the
   * `"cancelled"` error code. Does nothing when no download is running.
   */
  void CancelDownload();

  /**
   * @brief Whether a verified update is ready to install.
   *
   * @return true after DownloadUpdate() returned true, until CheckForUpdates() clears
   *   the result.
   */
  bool IsUpdateDownloaded() const;

  /**
   * @brief Start installing the downloaded update.
   *
   * Re-verifies the staged package (existence, target identity, metadata, digest and
   * Ed25519 signature) while holding the per-application cross-process lock, then starts
   * the platform installer. Blocks until the installer has been started. The caller must
   * quit the process as soon as this returns true: the installer waits for this process to
   * exit, then replaces the application and starts it again (on Windows the installer
   * decides whether to start it). dazzle_updater never quits the application itself, so
   * that each UI framework can run its own shutdown, saving documents and closing windows.
   *
   * @return true if the installer was started; false if it was not and the application
   *   should keep running, in which case GetErrorMessage() says why.
   *
   * @note Platform availability:
   * macOS: ✅ (zip holding a single `.app` matching CFBundleIdentifier; requires writable parent directory and no App Translocation)
   * Windows: ✅ (starts `exe` or `msi` via ShellExecuteExW / msiexec with installerArguments; external installer handles replacement and relaunch)
   * Linux: ✅ (zip holding a single top-level directory containing the running executable; requires system `unzip` and writable parent directory)
   * iOS: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   * Android: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   * OHOS: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   */
  bool InstallUpdate();

  /**
   * @brief Verify the outcome of the previous install handoff on a new launch.
   *
   * Reads and consumes the per-application install handoff record persisted by a previous
   * InstallUpdate() call, then compares GetCurrentVersion() against the expected target
   * version:
   * - `"none"`: no unacknowledged install handoff exists.
   * - `"pending"`: InstallUpdate() already handed off in this same process; the record is
   *   left on disk for the next launch to verify.
   * - `"confirmed"`: the running version reached or exceeded the expected target version.
   * - `"handoff-failed"`: the previous InstallUpdate() failed before or while starting the
   *   platform installer; GetLastInstallErrorCode() and GetLastInstallErrorMessage() hold
   *   the reason.
   * - `"unknown"`: a pending handoff was recorded by an earlier launch, but this launch is
   *   still running an older or unparseable version (for example when an external installer
   *   exited without replacing the application or returned no exit code).
   *
   * Consumed results are removed from disk so later launches return `"none"` instead of
   * reporting the same outcome repeatedly; repeated calls within the same launch return
   * the cached result.
   *
   * @return One of `"none"`, `"pending"`, `"confirmed"`, `"handoff-failed"`, or `"unknown"`.
   */
  std::string VerifyLastInstall();

  /**
   * @brief The status of the last recorded or verified install handoff.
   *
   * @return `"none"`, `"pending"`, `"confirmed"`, `"handoff-failed"`, or `"unknown"`.
   */
  std::string GetLastInstallStatus() const;

  /**
   * @brief The version that was running before the last install handoff.
   *
   * @return The original version, or `""` when GetLastInstallStatus() is `"none"`.
   */
  std::string GetLastInstallFromVersion() const;

  /**
   * @brief The expected target version of the last install handoff.
   *
   * @return The target version, or `""` when GetLastInstallStatus() is `"none"`.
   */
  std::string GetLastInstallTargetVersion() const;

  /**
   * @brief The error code recorded when GetLastInstallStatus() is `"handoff-failed"`.
   *
   * @return The error code, or `""` for other statuses.
   */
  std::string GetLastInstallErrorCode() const;

  /**
   * @brief The error message recorded when GetLastInstallStatus() is `"handoff-failed"`.
   *
   * @return The error message, or `""` for other statuses.
   */
  std::string GetLastInstallErrorMessage() const;

  /**
   * @brief Open the store or TestFlight page for the update found by the last check.
   *
   * Requires IsUpdateAvailable() to be true and GetUpdateAction() to be `"open-store"`.
   * Resolves the target with host configuration (SetStoreAppId() / SetStoreUrl()) taking
   * precedence over the release index, tries the native store app URI first, and falls
   * back to the official HTTPS page when the native store cannot be opened. Never
   * downloads or installs a package, never executes arbitrary URIs, and does not mark the
   * update as installed.
   *
   * @return true if the store page or its official HTTPS fallback was opened; false
   *   otherwise, in which case GetErrorCode() and GetErrorMessage() say why.
   *
   * @note Platform availability:
   * macOS: ✅ (LaunchServices via CoreServices; native store URI with official HTTPS fallback)
   * Windows: ✅ (ShellExecuteExW; native Microsoft Store URI with official HTTPS fallback)
   * Linux: ✅ (xdg-open; opens the official HTTPS page)
   * iOS: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   * Android: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   * OHOS: ❌ (not yet implemented; returns false with `"unsupported-platform"`)
   */
  bool OpenUpdateStore();

  /**
   * @brief The error message of the last failed action.
   *
   * English, for logs and for showing to the user as-is; an interface that localizes
   * should switch on GetErrorCode() instead.
   *
   * @return The message, e.g. "another operation is in progress"; "" when the last
   *   action succeeded.
   */
  std::string GetErrorMessage() const;

  /**
   * @brief The error code of the last failed action.
   *
   * A stable string, so an interface can pick text for the reason: "busy" (another
   * action or another instance of this application is updating), "unsupported-platform",
   * "no-update" (the action was called before the state it needs), "unknown-source"
   * (SetSource() named a source that is not registered), "invalid-version" (the current
   * version does not follow the version syntax), "invalid-channel",
   * "invalid-distribution", "unknown-distribution" (installation could not be verified),
   * "network", "invalid-index", "unsupported-format", "signature",
   * "package-missing", "target-mismatch", "disk-space", "cancelled", "permission",
   * "app-location", "installer", "invalid-store-target" or "store-open". New codes may be
   * added; existing codes keep their meaning.
   *
   * @return The error code; "" when the last action succeeded.
   */
  std::string GetErrorCode() const;

  // Prevent copying and moving
  Updater(const Updater&) = delete;
  Updater& operator=(const Updater&) = delete;
  Updater(Updater&&) = delete;
  Updater& operator=(Updater&&) = delete;

 private:
  Updater();
  ~Updater();

  /// Forgets the result of the last check, the last download and the last error. The
  /// caller holds mutex_.
  void ClearResultLocked();

  mutable std::mutex mutex_;

  // Configuration, as set through the public API.
  std::string source_;
  std::string current_version_;  // "" means the platform default.
  bool test_flight_build_comparison_enabled_ = false;
  std::string public_key_;
  std::string channel_;          // "" means "stable".
  std::string distribution_;     // "" means "standalone".
  std::string store_app_id_;
  std::string test_flight_invite_code_;
  std::string store_url_;

  // The result of the last successful check, the download state, and the last error.
  // The release fields are a flattened copy of the source's internal Release, so that
  // this header stays free of internal types. Guarded by mutex_.
  bool update_available_ = false;
  std::string update_version_;
  std::string update_display_version_;
  std::string update_channel_;
  std::string update_distribution_;
  std::string update_action_;
  std::string update_platform_;
  std::string update_release_notes_;
  std::string update_release_notes_url_;
  std::string update_download_url_;
  std::string update_signature_;
  std::string update_format_;
  std::string update_installer_arguments_;
  std::string update_apple_target_;  // Host ID or invitation captured for apple-auto.
  std::string update_store_app_id_;
  std::string update_store_url_;
  int64_t update_size_ = 0;

  bool update_downloaded_ = false;
  std::string downloaded_path_;
  std::string update_arch_;
  struct StagedState;
  std::unique_ptr<StagedState> staged_state_;
  double download_progress_ = 0.0;
  int64_t downloaded_bytes_ = 0;
  bool cancel_requested_ = false;
  bool action_running_ = false;

  std::string error_message_;
  std::string error_code_;
};

}  // namespace dazzle_updater
