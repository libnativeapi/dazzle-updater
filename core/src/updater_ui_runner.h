#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "foundation/updater_ui_preferences.h"
#include "updater_ui_port.h"
#include "updater_ui_state.h"
#include "updater_ui_strings.h"

// UpdaterUI's state machine, and the module's own worker thread.
//
// This is where ../specs/updater-ui.md's flow lives: every state, every button and
// every Updater call it makes, with no platform in sight. The backend draws what this
// decides, and the port performs the actions; both are injected, so a test drives the
// whole flow with a recording backend and a scripted port (core/tests/updater_ui_test.cpp).
// The public class (src/updater_ui.h) is a thin facade over one UiRunner.
//
// Threading (../specs/updater-ui.md, "线程"): every entry point locks, decides, asks the
// backend to draw and returns; anything that blocks — Updater's three actions — runs on
// the worker, one job at a time, so two runs can never overlap. While a download runs,
// the worker keeps the progress bar current instead of blocking on the download.
//
// The backend is called with the lock held, which is why a backend must never report an
// event from inside backend methods (see
// foundation/updater_ui_backend.h).

namespace dazzle_updater {
namespace internal {

/// Clock seam for UiRunner scheduling, backoff, snooze and rollback handling.
/// Tests inject a controllable clock to drive time deterministically without sleeping.
class UiClock {
 public:
  virtual ~UiClock() = default;

  /// Current wall-clock time in Unix epoch seconds.
  virtual int64_t WallNowSeconds() const = 0;

  /// Current monotonic clock time in seconds (never moves backwards).
  virtual int64_t MonotonicNowSeconds() const = 0;
};

UiClock& GetSystemUiClock();

class UiRunner {
 public:
  UiRunner(UiBackend& backend, UpdaterPort& port, UiPreferencesStore& preferences,
           const UiStrings& strings, UiClock& clock = GetSystemUiClock());

  /// Stops the worker thread and waits for the job in flight, if any. An application
  /// calls this when it wants the thread gone before exiting; the process normally
  /// leaves it running and quits by quitting the application.
  ~UiRunner();

  bool CheckForUpdates();
  bool CheckForUpdatesInBackground();
  bool CheckForUpdatesIfDue();
  bool IsUpdateCheckDue() const;
  int64_t GetNextUpdateCheckDelaySeconds() const;
  int64_t GetLastUpdateCheckTime() const;
  void SetUpdateCheckInterval(int64_t seconds);
  int64_t GetUpdateCheckInterval() const;
  void SnoozeUpdateReminder(int64_t seconds);
  int64_t GetSnoozeUntil() const;
  bool IsVisible() const;

  // The examples can borrow the idle window without replacing its event sink.
  // The callback runs under mutex_, returns the next frame or kNone to close,
  // and must never call back into the runner.
  using PreviewStep = std::function<UiContent(const UiEvent&)>;
  bool ShowPreview(const UiContent& content, PreviewStep step);

  void SetAppName(const std::string& name);
  std::string GetAppName() const;

  void SetAccentColor(const std::string& color);
  std::string GetAccentColor() const;

  void SetAppearance(const std::string& appearance);
  std::string GetAppearance() const;

  void SetBackgroundColor(const std::string& color);
  std::string GetBackgroundColor() const;

  void SetAutomaticChecksEnabled(bool enabled);
  bool IsAutomaticChecksEnabled() const;
  void SetAutomaticDownloadsEnabled(bool enabled);
  bool IsAutomaticDownloadsEnabled() const;
  void SetAutomaticDownloadsAllowed(bool allowed);
  bool IsAutomaticDownloadsAllowed() const;
  /// Back to the answers of a first run, in memory and in the store.
  void ResetPreferences();

  /// Waits until every queued job has finished. The backend draws asynchronously, so
  /// this says nothing about the windows; tests use it to know that a scripted round has
  /// reached its last state.
  void WaitForIdle();

 private:
  using Job = std::function<void()>;

  /// Tracks elapsed seconds since an event while staying immune to backwards wall-clock
  /// jumps (via monotonic time) and still advancing across system sleep/resume (via
  /// forward wall-clock jumps).
  struct ElapsedTracker {
    bool active = false;
    int64_t wall_ref = 0;
    int64_t mono_ref = 0;
    int64_t base_elapsed = 0;
  };

  /// Tracks remaining seconds until a future deadline (backoff or snooze) with the same
  /// rollback and sleep/resume resilience.
  struct MonotonicAnchor {
    bool active = false;
    int64_t wall_ref = 0;
    int64_t mono_ref = 0;
    int64_t remaining_at_ref = 0;
  };

  // Entry points' bodies, for callers that already hold mutex_ (the event handler).
  bool CheckForUpdatesLocked();
  bool CheckForUpdatesInBackgroundLocked();
  bool CheckForUpdatesIfDueLocked();
  void OnEventLocked(const UiEvent& event);

  void LoadPreferencesLocked() const;
  void InitTrackersFromPreferencesLocked(bool persist_if_normalized) const;
  void NormalizeClockLocked(bool persist_if_normalized) const;
  int64_t EffectiveCheckIntervalLocked() const;
  int64_t NextCheckDelaySecondsLocked(bool persist_if_normalized) const;
  void ClearSnoozeLocked(bool persist);
  void SetSnoozeLocked(int64_t duration_seconds, const std::string& version, bool persist);
  std::string AppNameLocked() const;
  UiContent ContentLocked(UiState state) const;

  /// Asks the backend to draw `state`'s content and remembers it as the state on screen.
  void ShowLocked(UiState state);
  void ShowErrorLocked(UiErrorStep step);
  void HideLocked();

  /// Starts a round over: the running check's answer, if there is one, belongs to
  /// nobody any more.
  void InvalidateRoundLocked();

  void StartCheckLocked(bool show_result);
  void StartDownloadLocked(bool silent);
  void StartInstallLocked();
  void StartOpenStoreLocked();

  void EnqueueLocked(Job job);
  void WorkerMain();

  // The worker's jobs. They call the port without the lock, then lock to apply.
  void RunCheck();
  void RunDownload(uint64_t round, bool silent);
  void RunInstall(uint64_t round);
  void RunOpenStore(uint64_t round);

  UiBackend& backend_;
  UpdaterPort& port_;
  UiPreferencesStore& preferences_store_;
  /// The wording, resolved once by the caller: the state machine never asks the system
  /// itself, so a test can drive every state in one language.
  const UiStrings& strings_;
  UiClock& clock_;

  mutable std::mutex mutex_;

  // Configuration and what the module remembers for the user.
  std::string app_name_;  // "" means the platform's own name
  std::string accent_color_;
  std::string appearance_;  // "" means "system"
  std::string background_color_;
  bool automatic_downloads_allowed_ = true;
  /// Read from the platform's store on first use, then held; `mutable` because the
  /// const getters are the ones that may be the first to ask (see LoadPreferencesLocked).
  mutable UiPreferences preferences_;
  mutable bool preferences_loaded_ = false;
  mutable bool clock_normalized_dirty_ = false;
  mutable ElapsedTracker last_check_tracker_;
  mutable MonotonicAnchor retry_anchor_;
  mutable MonotonicAnchor snooze_anchor_;
  uint64_t preferences_generation_ = 0;
  /// The permission prompt's check box, until the user answers it.
  bool permission_downloads_ = false;

  // The round on screen: `visible_` is whether one of our windows is up, `state_` which
  // state it draws, and `round_` a token that invalidates a flow the user has left.
  PreviewStep preview_;
  bool visible_ = false;
  UiState state_ = UiState::kChecking;
  UiErrorStep error_step_ = UiErrorStep::kCheck;
  uint64_t round_ = 0;

  // The check in flight, if any: `check_round_` is the round whose answer is shown (0
  // when nobody wants it), and `check_show_result_` whether it is a user's check or a
  // silent one.
  bool check_in_flight_ = false;
  uint64_t check_round_ = 0;
  uint64_t check_prefs_generation_ = 0;
  bool check_show_result_ = false;
  bool download_in_flight_ = false;
  bool open_store_in_flight_ = false;

  // The package a user skipped while it was already downloaded: Updater keeps the file
  // until its next check clears it, so UpdaterUI stops offering it in the meantime.
  bool ignored_download_ = false;

  // The worker: one job at a time, started with the first job.
  std::thread worker_;
  bool worker_started_ = false;
  bool stopping_ = false;
  bool busy_ = false;
  std::deque<Job> jobs_;
  std::condition_variable job_cv_;
  std::condition_variable idle_cv_;
};

UiRunner& GetUiRunner();

}  // namespace internal
}  // namespace dazzle_updater
