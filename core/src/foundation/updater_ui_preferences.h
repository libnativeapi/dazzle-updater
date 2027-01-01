#pragma once

#include <cstdint>
#include <string>
#include <vector>

// The user's own settings that UpdaterUI needs: what ../specs/updater-ui.md,
// "用户偏好", stores in the platform's user preferences, plus the language the windows
// are worded in.
//
// A seam, like the windows themselves: the implementation lives in
// platform/<os>/updater_ui_preferences_<os>.*, and a platform that provides no file uses
// the cross-platform default (foundation/updater_ui_preferences_default.cpp), which keeps
// the answer in memory for the life of the process, so a platform without a store still
// behaves the same within one run. It is an object rather than free functions because the
// state machine holds one store for its lifetime and a test substitutes its own — the
// functions never throw.

namespace dazzle_updater {

/// Default interval between scheduled automatic update checks (24 hours).
inline constexpr int64_t kDefaultUpdateCheckIntervalSeconds = 86400;
/// Minimum allowed interval between scheduled automatic update checks (1 hour).
inline constexpr int64_t kMinUpdateCheckIntervalSeconds = 3600;
/// Maximum allowed interval between scheduled automatic update checks (365 days).
inline constexpr int64_t kMaxUpdateCheckIntervalSeconds = 365 * 86400;
/// Maximum allowed snooze / remind-later duration (30 days).
inline constexpr int64_t kMaxSnoozeSeconds = 30 * 86400;

/// What UpdaterUI remembers for the user on their behalf.
struct UiPreferences {
  /// False until the user answered the permission prompt, or the application called
  /// UpdaterUI::SetAutomaticChecksEnabled() itself. The window asks only while this is
  /// false; `automatic_checks` is meaningless until then.
  bool automatic_checks_answered = false;
  bool automatic_checks = false;
  bool automatic_downloads = false;
  /// The version the user skipped, or "" when none is skipped.
  std::string skipped_version;

  /// Configured check interval in seconds, or 0 for the default (24 hours).
  int64_t check_interval_seconds = 0;
  /// Unix epoch seconds of the last successful update check, or 0 if never checked.
  int64_t last_check_time = 0;
  /// Number of consecutive failed background checks since the last successful check.
  int32_t consecutive_check_failures = 0;
  /// Unix epoch seconds when the next retry after failure is eligible, or 0 if none.
  int64_t next_retry_time = 0;
  /// Unix epoch seconds until which update reminders are snoozed, or 0 if not snoozed.
  int64_t snooze_until = 0;
  /// The version that was snoozed, or "" when snoozed without a version or not snoozed.
  std::string snoozed_version;
};

/// Where this platform keeps those answers.
class UiPreferencesStore {
 public:
  virtual ~UiPreferencesStore() = default;

  /// The stored answers; all-default when nothing is stored yet.
  virtual UiPreferences Read() = 0;

  /// Replaces what was stored. Called with the whole struct, so a platform store writes
  /// the values it knows about and leaves the rest alone.
  virtual void Write(const UiPreferences& preferences) = 0;
};

/// The store for this platform and this build; never null, never throws.
UiPreferencesStore& GetUiPreferencesStore();

/// The user's preferred languages, most preferred first, as BCP-47 tags such as
/// "zh-Hans-CN" or "en-US"; empty when the platform cannot tell. UpdaterUI uses the first
/// tag it has wording for and falls back to English.
std::vector<std::string> UiPreferredLanguages();

}  // namespace dazzle_updater
