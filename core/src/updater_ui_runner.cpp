#include "updater_ui_runner.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <limits>
#include <utility>

#include "foundation/system.h"
#include "updater_ui_color.h"
#include "updater_ui_content.h"
#include "updater_ui_strings.h"

namespace dazzle_updater {
namespace internal {
namespace {

/// How often the progress bar is refreshed while a download runs. Updater's
/// GetDownloadProgress() may be read from any thread while DownloadUpdate() blocks, which
/// is what this loop is for (../specs/updater-ui.md, "窗口与流程").
constexpr int kProgressIntervalMs = 100;

/// Exponential failure backoff: 5m, 10m, 20m, 40m, ..., capped at 24h, with ±20%
/// deterministic bounded jitter.
constexpr int64_t kInitialBackoffSeconds = 300;
constexpr int64_t kMaxBackoffSeconds = 86400;
constexpr int32_t kMaxTrackedFailures = 30;

class SystemUiClock final : public UiClock {
 public:
  int64_t WallNowSeconds() const override {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::seconds>(now).count();
  }

  int64_t MonotonicNowSeconds() const override {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::seconds>(now).count();
  }
};

uint64_t SplitMix64(uint64_t x) {
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}

int64_t BaseBackoffSeconds(int32_t failures) {
  if (failures <= 0) {
    return 0;
  }
  const int shift = failures - 1 > 10 ? 10 : (failures - 1);
  const int64_t delay = kInitialBackoffSeconds << shift;
  return delay > kMaxBackoffSeconds ? kMaxBackoffSeconds : delay;
}

int64_t BackoffMaxJitterSeconds(int64_t base) { return base / 5; }

int64_t BackoffUpperBoundSeconds(int32_t failures) {
  const int64_t base = BaseBackoffSeconds(failures);
  return base + BackoffMaxJitterSeconds(base);
}

int64_t ComputeBackoffDelaySeconds(int32_t failures, int64_t now_wall,
                                   const std::string& app_name) {
  const int64_t base = BaseBackoffSeconds(failures);
  if (base <= 0) {
    return 0;
  }
  const int64_t max_jitter = BackoffMaxJitterSeconds(base);
  if (max_jitter <= 0) {
    return base;
  }
  uint64_t seed = SplitMix64(static_cast<uint64_t>(now_wall));
  seed ^= SplitMix64(static_cast<uint64_t>(failures));
  for (unsigned char ch : app_name) {
    seed = SplitMix64(seed ^ static_cast<uint64_t>(ch));
  }
  const uint64_t span = static_cast<uint64_t>(max_jitter) * 2ULL + 1ULL;
  const int64_t jitter = static_cast<int64_t>(SplitMix64(seed) % span) - max_jitter;
  return base + jitter;
}

int64_t SafeAddSeconds(int64_t a, int64_t b) {
  if (b > 0 && a > std::numeric_limits<int64_t>::max() - b) {
    return std::numeric_limits<int64_t>::max();
  }
  if (b < 0 && a < std::numeric_limits<int64_t>::min() - b) {
    return std::numeric_limits<int64_t>::min();
  }
  return a + b;
}

int64_t ClampIntervalSeconds(int64_t seconds) {
  if (seconds <= 0) {
    return kDefaultUpdateCheckIntervalSeconds;
  }
  if (seconds < kMinUpdateCheckIntervalSeconds) {
    return kMinUpdateCheckIntervalSeconds;
  }
  if (seconds > kMaxUpdateCheckIntervalSeconds) {
    return kMaxUpdateCheckIntervalSeconds;
  }
  return seconds;
}

}  // namespace

UiClock& GetSystemUiClock() {
  static SystemUiClock clock;
  return clock;
}

UiRunner::UiRunner(UiBackend& backend, UpdaterPort& port, UiPreferencesStore& preferences,
                   const UiStrings& strings, UiClock& clock)
    : backend_(backend),
      port_(port),
      preferences_store_(preferences),
      strings_(strings),
      clock_(clock) {
  // The backend reports button presses back here, from its own UI thread.
  backend_.SetEventSink([this](const UiEvent& event) {
    std::lock_guard<std::mutex> lock(mutex_);
    OnEventLocked(event);
  });
}

UiRunner::~UiRunner() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  job_cv_.notify_all();
  // Joined, and only after whatever was queued has run: the thread outlives no member of
  // this object. The module's own singleton is never destroyed — an application quits
  // through its platform, not through unwinding statics — so this is the path a test
  // takes, and a test's jobs are short.
  if (worker_.joinable()) {
    worker_.join();
  }
}

// --- what the application calls -----------------------------------------------------

bool UiRunner::CheckForUpdates() {
  std::lock_guard<std::mutex> lock(mutex_);
  return CheckForUpdatesLocked();
}

bool UiRunner::CheckForUpdatesInBackground() {
  std::lock_guard<std::mutex> lock(mutex_);
  return CheckForUpdatesInBackgroundLocked();
}

bool UiRunner::CheckForUpdatesIfDue() {
  std::lock_guard<std::mutex> lock(mutex_);
  return CheckForUpdatesIfDueLocked();
}

bool UiRunner::IsUpdateCheckDue() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return NextCheckDelaySecondsLocked(/*persist_if_normalized=*/false) == 0;
}

int64_t UiRunner::GetNextUpdateCheckDelaySeconds() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return NextCheckDelaySecondsLocked(/*persist_if_normalized=*/false);
}

int64_t UiRunner::GetLastUpdateCheckTime() const {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadPreferencesLocked();
  NormalizeClockLocked(/*persist_if_normalized=*/false);
  return preferences_.last_check_time;
}

void UiRunner::SetUpdateCheckInterval(int64_t seconds) {
  if (seconds < 0) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  LoadPreferencesLocked();
  preferences_.check_interval_seconds = seconds == 0 ? 0 : ClampIntervalSeconds(seconds);
  preferences_store_.Write(preferences_);
}

int64_t UiRunner::GetUpdateCheckInterval() const {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadPreferencesLocked();
  return EffectiveCheckIntervalLocked();
}

void UiRunner::SnoozeUpdateReminder(int64_t seconds) {
  if (seconds < 0) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  LoadPreferencesLocked();
  if (seconds == 0) {
    ClearSnoozeLocked(/*persist=*/true);
    return;
  }
  const int64_t clamped = std::min<int64_t>(seconds, kMaxSnoozeSeconds);
  const std::string version = port_.IsUpdateAvailable() ? port_.GetUpdateVersion() : std::string();
  SetSnoozeLocked(clamped, version, /*persist=*/true);
}

int64_t UiRunner::GetSnoozeUntil() const {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadPreferencesLocked();
  NormalizeClockLocked(/*persist_if_normalized=*/false);
  if (!snooze_anchor_.active) {
    return 0;
  }
  const int64_t now_wall = clock_.WallNowSeconds();
  const int64_t now_mono = clock_.MonotonicNowSeconds();
  const int64_t elapsed_mono = std::max<int64_t>(0, now_mono - snooze_anchor_.mono_ref);
  const int64_t elapsed_wall =
      now_wall >= snooze_anchor_.wall_ref ? (now_wall - snooze_anchor_.wall_ref) : 0;
  const int64_t elapsed = std::max(elapsed_wall, elapsed_mono);
  if (elapsed >= snooze_anchor_.remaining_at_ref) {
    return 0;
  }
  return preferences_.snooze_until;
}

bool UiRunner::IsVisible() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return visible_;
}

bool UiRunner::ShowPreview(const UiContent& content, PreviewStep step) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!step || !backend_.IsAvailable() || busy_ || !jobs_.empty() || (visible_ && !preview_)) {
    if (visible_) {
      backend_.BringToFront();
    }
    return false;
  }
  if (preview_) {
    // Two variants of the same state may have different controls, not just progress.
    backend_.Hide();
  }
  preview_ = std::move(step);
  visible_ = true;
  backend_.Draw(content);
  return true;
}

void UiRunner::SetAppName(const std::string& name) {
  std::lock_guard<std::mutex> lock(mutex_);
  app_name_ = name;
}

std::string UiRunner::GetAppName() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return AppNameLocked();
}

void UiRunner::SetAccentColor(const std::string& color) {
  if (!color.empty() && !IsHexColor(color)) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (accent_color_ == color) {
    return;
  }
  accent_color_ = color;
  if (visible_) {
    backend_.UpdateAccentColor(color);
  }
}

std::string UiRunner::GetAccentColor() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return accent_color_;
}

void UiRunner::SetAppearance(const std::string& appearance) {
  std::string normalized;
  if (appearance.empty() || appearance == "system") {
    normalized.clear();
  } else if (appearance == "light" || appearance == "dark") {
    normalized = appearance;
  } else {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (appearance_ == normalized) {
    return;
  }
  appearance_ = normalized;
  if (visible_) {
    backend_.UpdateAppearance(normalized);
  }
}

std::string UiRunner::GetAppearance() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return appearance_.empty() ? std::string("system") : appearance_;
}

void UiRunner::SetBackgroundColor(const std::string& color) {
  if (!color.empty() && !IsHexColor(color)) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (background_color_ == color) {
    return;
  }
  background_color_ = color;
  if (visible_) {
    backend_.UpdateBackgroundColor(color);
  }
}

std::string UiRunner::GetBackgroundColor() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return background_color_;
}

void UiRunner::SetAutomaticChecksEnabled(bool enabled) {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadPreferencesLocked();
  preferences_.automatic_checks_answered = true;
  preferences_.automatic_checks = enabled;
  preferences_store_.Write(preferences_);
}

bool UiRunner::IsAutomaticChecksEnabled() const {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadPreferencesLocked();
  return preferences_.automatic_checks_answered && preferences_.automatic_checks;
}

void UiRunner::SetAutomaticDownloadsEnabled(bool enabled) {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadPreferencesLocked();
  preferences_.automatic_downloads = enabled;
  preferences_store_.Write(preferences_);
}

bool UiRunner::IsAutomaticDownloadsEnabled() const {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadPreferencesLocked();
  return automatic_downloads_allowed_ && preferences_.automatic_downloads;
}

void UiRunner::ResetPreferences() {
  std::lock_guard<std::mutex> lock(mutex_);
  preferences_ = UiPreferences{};
  preferences_loaded_ = true;  // these defaults are the answers now, not a stale read
  clock_normalized_dirty_ = false;
  last_check_tracker_ = {};
  retry_anchor_ = {};
  snooze_anchor_ = {};
  ++preferences_generation_;
  preferences_store_.Write(preferences_);
}

void UiRunner::SetAutomaticDownloadsAllowed(bool allowed) {
  std::lock_guard<std::mutex> lock(mutex_);
  automatic_downloads_allowed_ = allowed;
}

bool UiRunner::IsAutomaticDownloadsAllowed() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return automatic_downloads_allowed_;
}

// --- the flow ----------------------------------------------------------------------

bool UiRunner::CheckForUpdatesLocked() {
  LoadPreferencesLocked();
  if (!backend_.IsAvailable()) {
    return false;
  }
  if (visible_) {
    // A window is already up: the user gets it, not a second run.
    backend_.BringToFront();
    return true;
  }
  // A manual check explicitly supersedes any active remind-later snooze.
  ClearSnoozeLocked(/*persist=*/true);
  if (!ignored_download_ && port_.IsUpdateDownloaded()) {
    // Downloaded earlier in this process and kept for later: showing it again is what
    // the user asked for, and a new check would make Updater throw it away.
    InvalidateRoundLocked();
    ShowLocked(UiState::kDownloaded);
    return true;
  }
  if (download_in_flight_) {
    // An update is being downloaded for a round that had no window. The user asks now, so
    // the window appears with that download's progress instead of starting over.
    ShowLocked(UiState::kDownloading);
    return true;
  }
  if (check_in_flight_) {
    // A check is running: this round adopts its answer, and now it is a user's check, so
    // the answer is shown whatever it is.
    InvalidateRoundLocked();
    check_round_ = round_;
    check_show_result_ = true;
    ShowLocked(UiState::kChecking);
    return true;
  }
  StartCheckLocked(/*show_result=*/true);
  return true;
}

bool UiRunner::CheckForUpdatesInBackgroundLocked() {
  LoadPreferencesLocked();
  if (!backend_.IsAvailable()) {
    return false;
  }
  if (visible_) {
    return true;  // nothing to do: the user is already looking at this round
  }
  if (!ignored_download_ && port_.IsUpdateDownloaded()) {
    return true;  // the package is here; a silent check has nothing to add
  }
  if (!preferences_.automatic_checks_answered) {
    // The one-time question. The check this call was about carries on when the user
    // answers "Check Automatically" (see OnEventLocked).
    InvalidateRoundLocked();
    permission_downloads_ = false;
    ShowLocked(UiState::kPermission);
    return true;
  }
  if (!preferences_.automatic_checks) {
    return true;  // the user said no
  }
  if (download_in_flight_ || check_in_flight_) {
    return true;  // this round is already running a check or a silent download
  }
  StartCheckLocked(/*show_result=*/false);
  return true;
}

bool UiRunner::CheckForUpdatesIfDueLocked() {
  LoadPreferencesLocked();
  if (!backend_.IsAvailable()) {
    return false;
  }
  if (visible_) {
    return true;  // nothing to do: the user is already looking at this round
  }
  if (!ignored_download_ && port_.IsUpdateDownloaded()) {
    return true;  // the package is here; a silent check has nothing to add
  }
  if (!preferences_.automatic_checks_answered) {
    // First-run permission prompt before any automatic background check.
    InvalidateRoundLocked();
    permission_downloads_ = false;
    ShowLocked(UiState::kPermission);
    return true;
  }
  if (!preferences_.automatic_checks) {
    return true;  // the user said no: send no background request
  }
  if (download_in_flight_ || check_in_flight_) {
    return true;  // already running a check or a silent download
  }
  if (NextCheckDelaySecondsLocked(/*persist_if_normalized=*/true) > 0) {
    return true;  // not due yet (interval, backoff, or snooze)
  }
  StartCheckLocked(/*show_result=*/false);
  return true;
}

void UiRunner::StartCheckLocked(bool show_result) {
  InvalidateRoundLocked();
  check_in_flight_ = true;
  check_round_ = round_;
  check_prefs_generation_ = preferences_generation_;
  check_show_result_ = show_result;
  if (show_result) {
    ShowLocked(UiState::kChecking);
  }
  EnqueueLocked([this] { RunCheck(); });
}

void UiRunner::StartDownloadLocked(bool silent) {
  download_in_flight_ = true;
  if (!silent) {
    ShowLocked(UiState::kDownloading);
  }
  const uint64_t round = round_;
  EnqueueLocked([this, round, silent] { RunDownload(round, silent); });
}

void UiRunner::StartInstallLocked() {
  ShowLocked(UiState::kInstalling);
  const uint64_t round = round_;
  EnqueueLocked([this, round] { RunInstall(round); });
}

void UiRunner::StartOpenStoreLocked() {
  if (open_store_in_flight_) {
    return;
  }
  open_store_in_flight_ = true;
  const uint64_t round = round_;
  EnqueueLocked([this, round] { RunOpenStore(round); });
}

void UiRunner::RunCheck() {
  const bool checked = port_.CheckForUpdates();  // blocks; the lock is not held

  std::lock_guard<std::mutex> lock(mutex_);
  check_in_flight_ = false;
  const bool prefs_still_valid = check_prefs_generation_ == preferences_generation_;
  const bool round_active = check_round_ == round_;

  if (!checked) {
    if (prefs_still_valid && !check_show_result_) {
      const int64_t now_wall = clock_.WallNowSeconds();
      const int64_t now_mono = clock_.MonotonicNowSeconds();
      preferences_.consecutive_check_failures =
          std::min<int32_t>(preferences_.consecutive_check_failures + 1, kMaxTrackedFailures);
      const int64_t delay = ComputeBackoffDelaySeconds(preferences_.consecutive_check_failures,
                                                       now_wall, AppNameLocked());
      preferences_.next_retry_time = SafeAddSeconds(now_wall, delay);
      retry_anchor_ = {true, now_wall, now_mono, delay};
      clock_normalized_dirty_ = false;
      preferences_store_.Write(preferences_);
    }
    if (round_active && check_show_result_) {
      ShowErrorLocked(UiErrorStep::kCheck);
    }
    return;
  }

  // Check succeeded (whether manual or background): record last successful check time
  // and clear failure backoff unless ResetPreferences() happened while the check ran.
  bool prefs_dirty = false;
  if (prefs_still_valid) {
    const int64_t now_wall = clock_.WallNowSeconds();
    const int64_t now_mono = clock_.MonotonicNowSeconds();
    NormalizeClockLocked(/*persist_if_normalized=*/false);
    preferences_.last_check_time = now_wall > 0 ? now_wall : 0;
    last_check_tracker_ = {preferences_.last_check_time > 0, now_wall, now_mono, 0};
    preferences_.consecutive_check_failures = 0;
    preferences_.next_retry_time = 0;
    retry_anchor_ = {};
    prefs_dirty = true;
  }

  if (!port_.IsUpdateAvailable()) {
    if (prefs_still_valid &&
        (preferences_.snooze_until > 0 || !preferences_.snoozed_version.empty())) {
      preferences_.snooze_until = 0;
      preferences_.snoozed_version.clear();
      snooze_anchor_ = {};
      prefs_dirty = true;
    }
    if (prefs_dirty) {
      clock_normalized_dirty_ = false;
      preferences_store_.Write(preferences_);
    }
    if (round_active && check_show_result_) {
      ShowLocked(UiState::kUpToDate);
    }
    return;
  }

  if (!round_active) {
    if (prefs_dirty) {
      clock_normalized_dirty_ = false;
      preferences_store_.Write(preferences_);
    }
    return;  // the window was closed, or a later round took over: the answer is dropped
  }

  if (check_show_result_) {
    // A check the user asked for: every answer is shown, including a skipped version.
    if (prefs_dirty) {
      clock_normalized_dirty_ = false;
      preferences_store_.Write(preferences_);
    }
    ShowLocked(UiState::kAvailable);
    return;
  }

  // A silent check: only an update the user has not skipped or actively snoozed is shown.
  // A newer version supersedes both skip and snooze.
  const std::string found = port_.GetUpdateVersion();
  if (!preferences_.skipped_version.empty()) {
    if (preferences_.skipped_version == found) {
      if (prefs_dirty) {
        clock_normalized_dirty_ = false;
        preferences_store_.Write(preferences_);
      }
      return;
    }
    if (prefs_still_valid) {
      preferences_.skipped_version.clear();
      prefs_dirty = true;
    }
  }

  if (prefs_still_valid && snooze_anchor_.active) {
    const int64_t now_wall = clock_.WallNowSeconds();
    const int64_t now_mono = clock_.MonotonicNowSeconds();
    const int64_t elapsed_mono = std::max<int64_t>(0, now_mono - snooze_anchor_.mono_ref);
    const int64_t elapsed_wall =
        now_wall >= snooze_anchor_.wall_ref ? (now_wall - snooze_anchor_.wall_ref) : 0;
    const bool snooze_active = std::max(elapsed_wall, elapsed_mono) < snooze_anchor_.remaining_at_ref;
    if (snooze_active) {
      if (!preferences_.snoozed_version.empty() && preferences_.snoozed_version != found) {
        // Newer version supersedes snooze.
        preferences_.snooze_until = 0;
        preferences_.snoozed_version.clear();
        snooze_anchor_ = {};
        prefs_dirty = true;
      } else {
        if (prefs_dirty) {
          clock_normalized_dirty_ = false;
          preferences_store_.Write(preferences_);
        }
        return;
      }
    } else {
      preferences_.snooze_until = 0;
      preferences_.snoozed_version.clear();
      snooze_anchor_ = {};
      prefs_dirty = true;
    }
  } else if (prefs_still_valid &&
             (preferences_.snooze_until > 0 || !preferences_.snoozed_version.empty())) {
    preferences_.snooze_until = 0;
    preferences_.snoozed_version.clear();
    snooze_anchor_ = {};
    prefs_dirty = true;
  }

  if (prefs_dirty) {
    clock_normalized_dirty_ = false;
    preferences_store_.Write(preferences_);
  }

  if (port_.GetUpdateAction() != "open-store" && automatic_downloads_allowed_ &&
      preferences_.automatic_downloads) {
    StartDownloadLocked(/*silent=*/true);
    return;
  }
  ShowLocked(UiState::kAvailable);
}

void UiRunner::RunDownload(uint64_t round, bool silent) {
  // DownloadUpdate() blocks for as long as the package takes, so it runs on a thread of
  // its own while this one keeps the progress bar current.
  std::promise<bool> promise;
  std::future<bool> finished = promise.get_future();
  std::thread download([this, &promise] {
    bool downloaded = false;
    try {
      downloaded = port_.DownloadUpdate();
    } catch (...) {
      downloaded = false;
    }
    promise.set_value(downloaded);
  });

  while (finished.wait_for(std::chrono::milliseconds(kProgressIntervalMs)) !=
         std::future_status::ready) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (visible_ && round_ == round) {
      ShowLocked(UiState::kDownloading);  // same state: the bar and its text only
    }
  }
  const bool downloaded = finished.get();
  download.join();

  std::lock_guard<std::mutex> lock(mutex_);
  download_in_flight_ = false;
  if (round_ != round) {
    return;  // cancelled or closed: CancelDownload() makes the call return false
  }
  if (!downloaded) {
    // A download the user never saw — the silent one — fails quietly: there was no window
    // to report it in, and the spec's flow ends there (../specs/updater-ui.md).
    if (!silent) {
      ShowErrorLocked(UiErrorStep::kDownload);
    }
    return;
  }
  // The user's own download ends in the status window's Ready; a silent one was never
  // announced, so its first window is the Available one's Downloaded state.
  ignored_download_ = false;
  ShowLocked(silent ? UiState::kDownloaded : UiState::kReady);
}

void UiRunner::RunInstall(uint64_t round) {
  const bool installed = port_.InstallUpdate();  // blocks; the lock is not held

  std::lock_guard<std::mutex> lock(mutex_);
  if (round_ != round) {
    return;
  }
  if (!installed) {
    ShowErrorLocked(UiErrorStep::kInstall);
    return;
  }
  // The installer waits for this process to exit; the window stays up until it does.
  backend_.QuitApplication();
}

void UiRunner::RunOpenStore(uint64_t round) {
  const bool opened = port_.OpenUpdateStore();  // blocks; the lock is not held

  std::lock_guard<std::mutex> lock(mutex_);
  open_store_in_flight_ = false;
  if (round_ != round) {
    return;
  }
  if (!opened) {
    ShowErrorLocked(UiErrorStep::kOpenStore);
    return;
  }
  // Opening the store does not install the update or quit the application; subsequent
  // checks judge by the actual running version.
  HideLocked();
}

void UiRunner::OnEventLocked(const UiEvent& event) {
  if (preview_) {
    const UiContent next = preview_(event);
    if (next.window == UiWindow::kNone) {
      preview_ = {};
      HideLocked();
    } else {
      backend_.Draw(next);
    }
    return;
  }
  // The check box reports its own change, whether or not the round went on.
  if (event.kind == UiEventKind::kCheckboxChanged) {
    if (state_ == UiState::kPermission) {
      permission_downloads_ = automatic_downloads_allowed_ && event.flag;
    } else if (visible_) {
      preferences_.automatic_downloads = automatic_downloads_allowed_ && event.flag;
      preferences_store_.Write(preferences_);
    }
    return;
  }
  if (!visible_) {
    return;  // an event for a window this round has already left
  }

  switch (state_) {
    case UiState::kPermission:
      switch (event.kind) {
        case UiEventKind::kPrimary:  // Check Automatically
          preferences_.automatic_checks_answered = true;
          preferences_.automatic_checks = true;
          preferences_.automatic_downloads = automatic_downloads_allowed_ && permission_downloads_;
          preferences_store_.Write(preferences_);
          HideLocked();
          CheckForUpdatesInBackgroundLocked();  // the silent check it was asked before
          break;
        case UiEventKind::kSecondary:  // Don't Check
        case UiEventKind::kCancel:
        case UiEventKind::kClose:
          preferences_.automatic_checks_answered = true;
          preferences_.automatic_checks = false;
          preferences_store_.Write(preferences_);
          HideLocked();
          break;
        default:
          break;
      }
      break;

    case UiState::kAvailable:
    case UiState::kDownloaded:
      switch (event.kind) {
        case UiEventKind::kPrimary:
          ClearSnoozeLocked(/*persist=*/true);
          if (state_ == UiState::kAvailable) {
            if (port_.GetUpdateAction() == "open-store") {
              StartOpenStoreLocked();
            } else {
              StartDownloadLocked(/*silent=*/false);
            }
          } else {
            StartInstallLocked();
          }
          break;
        case UiEventKind::kSkip:
          preferences_.skipped_version = port_.GetUpdateVersion();
          ClearSnoozeLocked(/*persist=*/false);
          preferences_store_.Write(preferences_);
          // Skipping an update that is already downloaded also drops it: Updater keeps
          // the file until its next check, so this module stops offering it.
          ignored_download_ = state_ == UiState::kDownloaded;
          HideLocked();
          break;
        case UiEventKind::kSecondary:  // Later
        case UiEventKind::kCancel:
        case UiEventKind::kClose:
          // Later on Available/Downloaded snoozes automatic prompts for this version
          // until the next interval (or until a newer version / manual check). On
          // Downloaded, the package stays in Updater's cache for the rest of the process.
          SetSnoozeLocked(EffectiveCheckIntervalLocked(), port_.GetUpdateVersion(),
                          /*persist=*/true);
          HideLocked();
          break;
        default:
          break;
      }
      break;

    case UiState::kDownloading:
    case UiState::kChecking:
      switch (event.kind) {
        case UiEventKind::kCancel:
        case UiEventKind::kClose:
          if (state_ == UiState::kDownloading) {
            port_.CancelDownload();
          }
          // A check cannot be interrupted: it runs to the end and its answer is dropped.
          HideLocked();
          break;
        default:
          break;
      }
      break;

    case UiState::kReady:
      switch (event.kind) {
        case UiEventKind::kPrimary:
          ClearSnoozeLocked(/*persist=*/true);
          StartInstallLocked();
          break;
        case UiEventKind::kSecondary:
        case UiEventKind::kCancel:
        case UiEventKind::kClose:
          SetSnoozeLocked(EffectiveCheckIntervalLocked(), port_.GetUpdateVersion(),
                          /*persist=*/true);
          HideLocked();
          break;
        default:
          break;
      }
      break;

    case UiState::kUpToDate:
    case UiState::kError:
      switch (event.kind) {
        case UiEventKind::kPrimary:
        case UiEventKind::kSecondary:
        case UiEventKind::kCancel:
        case UiEventKind::kClose:
          HideLocked();
          break;
        default:
          break;
      }
      break;

    case UiState::kInstalling:
      break;  // no buttons, and the window cannot be closed
  }
}

// --- drawing and bookkeeping --------------------------------------------------------

std::string UiRunner::AppNameLocked() const {
  return app_name_.empty() ? AppNameFromPlatform() : app_name_;
}

UiContent UiRunner::ContentLocked(UiState state) const {
  ContentInput input;
  input.strings = &strings_;
  input.state = state;
  input.error_step = error_step_;
  input.app_name = AppNameLocked();
  input.accent_color = accent_color_;
  input.appearance = appearance_;
  input.background_color = background_color_;
  input.current_version = port_.GetCurrentVersion();
  input.update_version = port_.GetUpdateVersion();
  input.update_display_version = port_.GetUpdateDisplayVersion();
  input.update_distribution = port_.GetUpdateDistribution();
  input.update_action = port_.GetUpdateAction();
  input.release_notes = port_.GetUpdateReleaseNotes();
  input.release_notes_url = port_.GetUpdateReleaseNotesUrl();
  input.update_size = port_.GetUpdateSize();
  input.downloaded_bytes = port_.GetDownloadedBytes();
  input.progress = port_.GetDownloadProgress();
  input.error_code = port_.GetErrorCode();
  input.error_message = port_.GetErrorMessage();
  const bool store_distribution = port_.GetDistribution() != "standalone";
  input.show_automatic_downloads =
      automatic_downloads_allowed_ &&
      !(state == UiState::kPermission && store_distribution);
  input.automatic_downloads_checked = state == UiState::kPermission
                                          ? (!store_distribution && permission_downloads_)
                                          : (automatic_downloads_allowed_ &&
                                             preferences_.automatic_downloads);
  return BuildContent(input);
}

void UiRunner::ShowLocked(UiState state) {
  state_ = state;
  visible_ = true;
  backend_.Draw(ContentLocked(state));
}

void UiRunner::ShowErrorLocked(UiErrorStep step) {
  error_step_ = step;
  ShowLocked(UiState::kError);
}

void UiRunner::HideLocked() {
  InvalidateRoundLocked();
  visible_ = false;
  backend_.Hide();
}

void UiRunner::InvalidateRoundLocked() {
  ++round_;
  // A check that is still running now answers a round nobody is waiting for.
  check_round_ = 0;
}

void UiRunner::LoadPreferencesLocked() const {
  if (preferences_loaded_) {
    return;
  }
  preferences_ = preferences_store_.Read();
  preferences_loaded_ = true;
  InitTrackersFromPreferencesLocked(/*persist_if_normalized=*/false);
}

void UiRunner::InitTrackersFromPreferencesLocked(bool persist_if_normalized) const {
  const int64_t now_wall = clock_.WallNowSeconds();
  const int64_t now_mono = clock_.MonotonicNowSeconds();
  bool changed = false;

  int64_t rollback_delta = 0;
  if (preferences_.last_check_time < 0) {
    preferences_.last_check_time = 0;
    changed = true;
  } else if (preferences_.last_check_time > now_wall) {
    // Wall clock jumped backwards between runs: shift persisted scheduling timestamps
    // back by the observed rollback so next check is neither delayed indefinitely nor
    // fired immediately as a duplicate.
    rollback_delta = preferences_.last_check_time - now_wall;
    preferences_.last_check_time = now_wall > 0 ? now_wall : 0;
    changed = true;
  }

  if (preferences_.last_check_time > 0) {
    last_check_tracker_.active = true;
    last_check_tracker_.wall_ref = now_wall;
    last_check_tracker_.mono_ref = now_mono;
    last_check_tracker_.base_elapsed =
        now_wall >= preferences_.last_check_time ? (now_wall - preferences_.last_check_time) : 0;
  } else {
    last_check_tracker_ = {};
  }

  if (preferences_.consecutive_check_failures < 0) {
    preferences_.consecutive_check_failures = 0;
    changed = true;
  } else if (preferences_.consecutive_check_failures > kMaxTrackedFailures) {
    preferences_.consecutive_check_failures = kMaxTrackedFailures;
    changed = true;
  }

  if (preferences_.next_retry_time < 0) {
    preferences_.next_retry_time = 0;
    changed = true;
  } else if (preferences_.next_retry_time > 0) {
    if (rollback_delta > 0) {
      preferences_.next_retry_time = preferences_.next_retry_time > rollback_delta
                                         ? (preferences_.next_retry_time - rollback_delta)
                                         : 0;
      changed = true;
    }
    const int32_t failures =
        preferences_.consecutive_check_failures > 0 ? preferences_.consecutive_check_failures : 1;
    const int64_t max_backoff = BackoffUpperBoundSeconds(failures);
    const int64_t max_retry_wall = SafeAddSeconds(now_wall, max_backoff);
    if (preferences_.next_retry_time > max_retry_wall) {
      preferences_.next_retry_time = max_retry_wall;
      changed = true;
    }
  }
  if (preferences_.next_retry_time > now_wall) {
    retry_anchor_ = {true, now_wall, now_mono, preferences_.next_retry_time - now_wall};
  } else {
    if (preferences_.next_retry_time > 0) {
      preferences_.next_retry_time = 0;
      changed = true;
    }
    retry_anchor_ = {};
  }

  if (preferences_.snooze_until < 0) {
    preferences_.snooze_until = 0;
    preferences_.snoozed_version.clear();
    changed = true;
  } else if (preferences_.snooze_until > 0) {
    if (rollback_delta > 0) {
      preferences_.snooze_until = preferences_.snooze_until > rollback_delta
                                      ? (preferences_.snooze_until - rollback_delta)
                                      : 0;
      changed = true;
    }
    const int64_t max_snooze_wall = SafeAddSeconds(now_wall, kMaxSnoozeSeconds);
    if (preferences_.snooze_until > max_snooze_wall) {
      const int64_t fallback_snooze =
          std::min(EffectiveCheckIntervalLocked(), kMaxSnoozeSeconds);
      preferences_.snooze_until = SafeAddSeconds(now_wall, fallback_snooze);
      changed = true;
    }
  }
  if (preferences_.snooze_until > now_wall) {
    snooze_anchor_ = {true, now_wall, now_mono, preferences_.snooze_until - now_wall};
  } else {
    if (preferences_.snooze_until > 0 || !preferences_.snoozed_version.empty()) {
      preferences_.snooze_until = 0;
      preferences_.snoozed_version.clear();
      changed = true;
    }
    snooze_anchor_ = {};
  }

  if (changed) {
    clock_normalized_dirty_ = true;
    if (persist_if_normalized) {
      preferences_store_.Write(preferences_);
      clock_normalized_dirty_ = false;
    }
  }
}

void UiRunner::NormalizeClockLocked(bool persist_if_normalized) const {
  const int64_t now_wall = clock_.WallNowSeconds();
  const int64_t now_mono = clock_.MonotonicNowSeconds();
  bool changed = false;

  if (last_check_tracker_.active && now_wall < last_check_tracker_.wall_ref) {
    // Same-process backwards wall-clock jump: preserve true monotonic elapsed time and
    // re-anchor both the tracker and the persisted wall timestamp.
    const int64_t step = std::max<int64_t>(0, now_mono - last_check_tracker_.mono_ref);
    last_check_tracker_.base_elapsed = SafeAddSeconds(last_check_tracker_.base_elapsed, step);
    last_check_tracker_.wall_ref = now_wall;
    last_check_tracker_.mono_ref = now_mono;
    if (now_wall >= last_check_tracker_.base_elapsed) {
      preferences_.last_check_time = now_wall - last_check_tracker_.base_elapsed;
    } else {
      preferences_.last_check_time = now_wall > 0 ? now_wall : 0;
    }
    changed = true;
  }

  if (retry_anchor_.active) {
    if (now_wall < retry_anchor_.wall_ref) {
      const int64_t step = std::max<int64_t>(0, now_mono - retry_anchor_.mono_ref);
      const int64_t remaining = std::max<int64_t>(0, retry_anchor_.remaining_at_ref - step);
      if (remaining > 0) {
        retry_anchor_ = {true, now_wall, now_mono, remaining};
        preferences_.next_retry_time = SafeAddSeconds(now_wall, remaining);
      } else {
        retry_anchor_ = {};
        preferences_.next_retry_time = 0;
      }
      changed = true;
    } else {
      const int64_t elapsed =
          std::max(now_wall - retry_anchor_.wall_ref, std::max<int64_t>(0, now_mono - retry_anchor_.mono_ref));
      if (elapsed >= retry_anchor_.remaining_at_ref) {
        retry_anchor_ = {};
        if (preferences_.next_retry_time != 0) {
          preferences_.next_retry_time = 0;
          changed = true;
        }
      }
    }
  }

  if (snooze_anchor_.active) {
    if (now_wall < snooze_anchor_.wall_ref) {
      const int64_t step = std::max<int64_t>(0, now_mono - snooze_anchor_.mono_ref);
      const int64_t remaining = std::max<int64_t>(0, snooze_anchor_.remaining_at_ref - step);
      if (remaining > 0) {
        snooze_anchor_ = {true, now_wall, now_mono, remaining};
        preferences_.snooze_until = SafeAddSeconds(now_wall, remaining);
      } else {
        snooze_anchor_ = {};
        preferences_.snooze_until = 0;
        preferences_.snoozed_version.clear();
      }
      changed = true;
    } else {
      const int64_t elapsed = std::max(now_wall - snooze_anchor_.wall_ref,
                                       std::max<int64_t>(0, now_mono - snooze_anchor_.mono_ref));
      if (elapsed >= snooze_anchor_.remaining_at_ref) {
        snooze_anchor_ = {};
        if (preferences_.snooze_until != 0 || !preferences_.snoozed_version.empty()) {
          preferences_.snooze_until = 0;
          preferences_.snoozed_version.clear();
          changed = true;
        }
      }
    }
  }

  if (changed) {
    clock_normalized_dirty_ = true;
  }
  if (persist_if_normalized && clock_normalized_dirty_) {
    preferences_store_.Write(preferences_);
    clock_normalized_dirty_ = false;
  }
}

int64_t UiRunner::EffectiveCheckIntervalLocked() const {
  return ClampIntervalSeconds(preferences_.check_interval_seconds);
}

int64_t UiRunner::NextCheckDelaySecondsLocked(bool persist_if_normalized) const {
  LoadPreferencesLocked();
  if (!backend_.IsAvailable()) {
    return -1;
  }
  if (preferences_.automatic_checks_answered && !preferences_.automatic_checks) {
    return -1;
  }
  NormalizeClockLocked(persist_if_normalized);

  const int64_t now_wall = clock_.WallNowSeconds();
  const int64_t now_mono = clock_.MonotonicNowSeconds();
  const int64_t interval = EffectiveCheckIntervalLocked();

  int64_t interval_rem = 0;
  if (last_check_tracker_.active) {
    const int64_t step_wall =
        now_wall >= last_check_tracker_.wall_ref ? (now_wall - last_check_tracker_.wall_ref) : 0;
    const int64_t step_mono = std::max<int64_t>(0, now_mono - last_check_tracker_.mono_ref);
    const int64_t total_elapsed =
        SafeAddSeconds(last_check_tracker_.base_elapsed, std::max(step_wall, step_mono));
    interval_rem = total_elapsed < interval ? (interval - total_elapsed) : 0;
  }

  int64_t retry_rem = 0;
  if (retry_anchor_.active) {
    const int64_t elapsed_wall =
        now_wall >= retry_anchor_.wall_ref ? (now_wall - retry_anchor_.wall_ref) : 0;
    const int64_t elapsed_mono = std::max<int64_t>(0, now_mono - retry_anchor_.mono_ref);
    const int64_t elapsed = std::max(elapsed_wall, elapsed_mono);
    retry_rem =
        elapsed < retry_anchor_.remaining_at_ref ? (retry_anchor_.remaining_at_ref - elapsed) : 0;
  }

  int64_t snooze_rem = 0;
  if (snooze_anchor_.active) {
    const int64_t elapsed_wall =
        now_wall >= snooze_anchor_.wall_ref ? (now_wall - snooze_anchor_.wall_ref) : 0;
    const int64_t elapsed_mono = std::max<int64_t>(0, now_mono - snooze_anchor_.mono_ref);
    const int64_t elapsed = std::max(elapsed_wall, elapsed_mono);
    snooze_rem =
        elapsed < snooze_anchor_.remaining_at_ref ? (snooze_anchor_.remaining_at_ref - elapsed) : 0;
  }

  const int64_t remaining = std::max({interval_rem, retry_rem, snooze_rem});
  const bool busy = visible_ || check_in_flight_ || download_in_flight_ ||
                    (!ignored_download_ && port_.IsUpdateDownloaded());
  if (busy) {
    return remaining > 0 ? remaining : interval;
  }
  if (!preferences_.automatic_checks_answered) {
    return 0;
  }
  return remaining;
}

void UiRunner::ClearSnoozeLocked(bool persist) {
  const bool had_snooze =
      preferences_.snooze_until != 0 || !preferences_.snoozed_version.empty() || snooze_anchor_.active;
  preferences_.snooze_until = 0;
  preferences_.snoozed_version.clear();
  snooze_anchor_ = {};
  if (persist && had_snooze) {
    clock_normalized_dirty_ = false;
    preferences_store_.Write(preferences_);
  }
}

void UiRunner::SetSnoozeLocked(int64_t duration_seconds, const std::string& version, bool persist) {
  const int64_t clamped = std::clamp<int64_t>(duration_seconds, 1, kMaxSnoozeSeconds);
  const int64_t now_wall = clock_.WallNowSeconds();
  const int64_t now_mono = clock_.MonotonicNowSeconds();
  preferences_.snooze_until = SafeAddSeconds(now_wall, clamped);
  preferences_.snoozed_version = version;
  snooze_anchor_ = {true, now_wall, now_mono, clamped};
  if (persist) {
    clock_normalized_dirty_ = false;
    preferences_store_.Write(preferences_);
  }
}

// --- the worker ---------------------------------------------------------------------

void UiRunner::EnqueueLocked(Job job) {
  jobs_.push_back(std::move(job));
  if (!worker_started_) {
    worker_started_ = true;
    worker_ = std::thread([this] { WorkerMain(); });
  }
  job_cv_.notify_one();
}

void UiRunner::WorkerMain() {
  for (;;) {
    Job job;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      job_cv_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
      if (jobs_.empty()) {
        return;  // stopping_
      }
      job = std::move(jobs_.front());
      jobs_.pop_front();
      busy_ = true;
    }
    job();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      busy_ = false;
    }
    idle_cv_.notify_all();
  }
}

void UiRunner::WaitForIdle() {
  std::unique_lock<std::mutex> lock(mutex_);
  idle_cv_.wait(lock, [this] { return jobs_.empty() && !busy_; });
}

}  // namespace internal
}  // namespace dazzle_updater
