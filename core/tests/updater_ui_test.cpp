#include "test_support.h"

#include "../examples/updater_ui_example/preview.h"

#include "../src/foundation/system.h"
#include "../src/foundation/updater_ui_preferences.h"
#include "../src/updater_ui_color.h"
#include "../src/updater_ui_content.h"
#include "../src/updater_ui_runner.h"
#include "../src/updater_ui_state.h"
#include "../src/updater_ui_strings.h"

#include "../src/release_index_source.h"
#include "../src/updater.h"
#ifdef DAZZLE_STORE_ONLY
#include "../src/foundation/http.h"
#include "../src/store_target.h"
#include "../src/updater_ui.h"
#include <cstdlib>
#endif

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

// The state machine of specs/updater-ui.md, driven without a network, a package, an
// installer or a window: the port below is scripted by each test, and the backend keeps
// every state it was asked to draw. This is the "record every state transition with a
// fake Impl" of the spec's rollout step 1.
//
// Everything the module reaches outside itself is injected, so no test depends on the
// machine's language, its user preferences or Updater's real state.

using dazzle_updater::UiPreferences;
using dazzle_updater::UiPreferencesStore;
using dazzle_updater::internal::UiBackend;
using dazzle_updater::internal::UiClock;
using dazzle_updater::internal::UiContent;
using dazzle_updater::internal::UiEvent;
using dazzle_updater::internal::UiEventKind;
using dazzle_updater::internal::UiRunner;
using dazzle_updater::internal::UiState;
using dazzle_updater::internal::UiWindow;
using dazzle_updater::internal::UpdaterPort;

namespace {

constexpr auto kWait = std::chrono::seconds(5);

/// Controllable wall + monotonic clock for deterministic scheduling, backoff, snooze,
/// sleep/resume and clock-rollback tests.
class FakeClock final : public UiClock {
 public:
  explicit FakeClock(int64_t wall = 1700000000, int64_t mono = 1000)
      : wall_(wall), mono_(mono) {}

  int64_t WallNowSeconds() const override { return wall_.load(); }
  int64_t MonotonicNowSeconds() const override { return mono_.load(); }

  void Advance(int64_t seconds) {
    wall_.fetch_add(seconds);
    mono_.fetch_add(seconds);
  }

  void AdvanceWallOnly(int64_t seconds) { wall_.fetch_add(seconds); }
  void AdvanceMonotonicOnly(int64_t seconds) { mono_.fetch_add(seconds); }
  void SetWall(int64_t wall) { wall_.store(wall); }
  void SetMonotonic(int64_t mono) { mono_.store(mono); }

 private:
  std::atomic<int64_t> wall_;
  std::atomic<int64_t> mono_;
};

/// What a test's user has told UpdaterUI before the round starts.
class MemoryStore final : public UiPreferencesStore {
 public:
  UiPreferences Read() override {
    std::lock_guard<std::mutex> lock(mutex_);
    return preferences_;
  }

  void Write(const UiPreferences& preferences) override {
    std::lock_guard<std::mutex> lock(mutex_);
    preferences_ = preferences;
  }

 private:
  std::mutex mutex_;
  UiPreferences preferences_;
};

/// The Updater a test scripts.
///
/// `GateChecks()` and `GateDownloads()` hold one of the blocking calls on the worker
/// until `Release()` (or, for a download, `CancelDownload()`), which is what makes
/// "a second request adopts the running check" and "closing the window cancels the
/// download" observable.
class ScriptedPort final : public UpdaterPort {
 public:
  bool check_ok = true;
  bool has_update = true;
  bool download_ok = true;
  bool install_ok = true;
  bool open_store_ok = true;
  std::string distribution = "standalone";
  std::string update_distribution = "standalone";
  std::string update_action = "install";
  std::string version = "1.2.3";
  std::string display_version = "1.2.3";
  std::string notes;
  std::string notes_url;
  int64_t size = 0;
  std::string error_code = "network";
  std::string error_message = "the update server is unreachable";
  std::string current_version = "1.0.0";

  std::atomic<int> checks{0};
  std::atomic<int> downloads{0};
  std::atomic<int> installs{0};
  std::atomic<int> open_stores{0};
  std::atomic<int> cancels{0};
  std::atomic<double> progress{0.0};

  void GateChecks() {
    std::lock_guard<std::mutex> lock(gate_mutex_);
    gate_checks_ = true;
    check_started_ = false;
    check_released_ = false;
  }

  bool AwaitCheckStarted() {
    std::unique_lock<std::mutex> lock(gate_mutex_);
    return check_started_cv_.wait_for(lock, kWait, [this] { return check_started_; });
  }

  void Release() {
    std::lock_guard<std::mutex> lock(gate_mutex_);
    check_released_ = true;
    check_cv_.notify_all();
  }

  void GateDownloads() {
    std::lock_guard<std::mutex> lock(gate_mutex_);
    gate_downloads_ = true;
    download_started_ = false;
    download_released_ = false;
    download_cancelled_ = false;
  }

  bool AwaitDownloadStarted() {
    std::unique_lock<std::mutex> lock(gate_mutex_);
    return download_started_cv_.wait_for(lock, kWait, [this] { return download_started_; });
  }

  bool CheckForUpdates() override {
    checks.fetch_add(1);
    {
      std::unique_lock<std::mutex> lock(gate_mutex_);
      check_started_ = true;
      check_started_cv_.notify_all();
      if (gate_checks_) {
        check_cv_.wait(lock, [this] { return check_released_; });
      }
    }
    // A check clears what the last one downloaded, as Updater's does.
    downloaded_.store(false);
    return check_ok;
  }

  bool IsUpdateAvailable() const override { return check_ok && has_update; }
  std::string GetUpdateVersion() const override { return has_update ? version : std::string(); }
  std::string GetUpdateDisplayVersion() const override {
    return has_update ? display_version : std::string();
  }
  std::string GetUpdateDistribution() const override {
    return has_update ? update_distribution : std::string();
  }
  std::string GetUpdateAction() const override {
    return has_update ? update_action : std::string();
  }
  std::string GetUpdateReleaseNotes() const override { return has_update ? notes : std::string(); }
  std::string GetUpdateReleaseNotesUrl() const override {
    return has_update ? notes_url : std::string();
  }
  int64_t GetUpdateSize() const override { return has_update ? size : 0; }

  bool DownloadUpdate() override {
    downloads.fetch_add(1);
    {
      std::unique_lock<std::mutex> lock(gate_mutex_);
      download_started_ = true;
      download_started_cv_.notify_all();
      if (gate_downloads_) {
        download_cv_.wait(lock, [this] { return download_released_; });
      }
    }
    const bool downloaded = download_ok && !download_cancelled_.load();
    downloaded_.store(downloaded);
    progress.store(downloaded ? 1.0 : 0.0);
    return downloaded;
  }

  double GetDownloadProgress() const override { return progress.load(); }

  void CancelDownload() override {
    cancels.fetch_add(1);
    download_cancelled_.store(true);
    ReleaseDownload();  // Updater's cancel makes the blocked download return
  }

  bool IsUpdateDownloaded() const override { return downloaded_.load(); }

  bool InstallUpdate() override {
    installs.fetch_add(1);
    return install_ok;
  }

  bool OpenUpdateStore() override {
    open_stores.fetch_add(1);
    return open_store_ok;
  }

  std::string GetDistribution() const override { return distribution; }
  std::string GetErrorCode() const override { return error_code; }
  std::string GetErrorMessage() const override { return error_message; }
  std::string GetCurrentVersion() const override { return current_version; }

  /// Lets the gated download finish.
  void ReleaseDownload() {
    std::lock_guard<std::mutex> lock(gate_mutex_);
    download_released_ = true;
    download_cv_.notify_all();
  }

 private:
  std::atomic<bool> downloaded_{false};
  std::atomic<bool> download_cancelled_{false};
  std::mutex gate_mutex_;
  std::condition_variable check_cv_;
  std::condition_variable check_started_cv_;
  std::condition_variable download_cv_;
  std::condition_variable download_started_cv_;
  bool gate_checks_ = false;
  bool check_started_ = false;
  bool check_released_ = false;
  bool gate_downloads_ = false;
  bool download_started_ = false;
  bool download_released_ = false;
};

/// The windows a test records: every state asked for, plus the calls that carry no
/// content (Hide, BringToFront, QuitApplication).
class RecordingBackend final : public UiBackend {
 public:
  bool available = true;

  bool IsAvailable() const override { return available; }

  void Draw(const UiContent& content) override {
    std::lock_guard<std::mutex> lock(mutex_);
    drawn_.push_back(content);
  }

  void UpdateAccentColor(const std::string& color) override {
    std::lock_guard<std::mutex> lock(mutex_);
    accents_.push_back(color);
  }

  std::vector<std::string> Accents() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return accents_;
  }

  void UpdateAppearance(const std::string& appearance) override {
    std::lock_guard<std::mutex> lock(mutex_);
    appearances_.push_back(appearance);
  }

  std::vector<std::string> Appearances() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return appearances_;
  }

  void UpdateBackgroundColor(const std::string& color) override {
    std::lock_guard<std::mutex> lock(mutex_);
    background_colors_.push_back(color);
  }

  std::vector<std::string> BackgroundColors() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return background_colors_;
  }

  void Hide() override {
    std::lock_guard<std::mutex> lock(mutex_);
    ++hides_;
  }

  void BringToFront() override {
    std::lock_guard<std::mutex> lock(mutex_);
    ++fronts_;
  }

  void QuitApplication() override {
    std::lock_guard<std::mutex> lock(mutex_);
    ++quits_;
  }

  void SetEventSink(std::function<void(const UiEvent&)> sink) override {
    std::lock_guard<std::mutex> lock(mutex_);
    sink_ = std::move(sink);
  }

  std::vector<UiContent> All() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return drawn_;
  }

  int Draws() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int>(drawn_.size());
  }

  UiContent Last() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return drawn_.empty() ? UiContent{} : drawn_.back();
  }

  UiState LastState() const { return Last().state; }

  /// The first content drawn for `state`, or a default one when it was never drawn.
  UiContent Find(UiState state) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const UiContent& content : drawn_) {
      if (content.state == state) {
        return content;
      }
    }
    return UiContent{};
  }

  bool Saw(UiState state) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const UiContent& content : drawn_) {
      if (content.state == state) {
        return true;
      }
    }
    return false;
  }

  int Hides() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return hides_;
  }

  int Fronts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return fronts_;
  }

  int Quits() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return quits_;
  }

  /// Reports a button press the way a window's UI thread would.
  void Send(UiEventKind kind, bool flag = false) const {
    std::function<void(const UiEvent&)> sink;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      sink = sink_;
    }
    if (sink) {
      UiEvent event;
      event.kind = kind;
      event.flag = flag;
      sink(event);
    }
  }

 private:
  mutable std::mutex mutex_;
  std::vector<UiContent> drawn_;
  std::vector<std::string> accents_;
  std::vector<std::string> appearances_;
  std::vector<std::string> background_colors_;
  std::function<void(const UiEvent&)> sink_;
  int hides_ = 0;
  int fronts_ = 0;
  int quits_ = 0;
};

/// One runner with everything it needs, for the length of a test.
class Fixture {
 public:
  Fixture()
      : strings(dazzle_updater::internal::UiStringsFor({"en"})),
        runner(new UiRunner(backend, port, store, strings, clock)) {
    runner->SetAppName("Test App");
  }

  ~Fixture() {
    runner->WaitForIdle();
    delete runner;
  }

  UiPreferences Preferences() { return store.Read(); }

  /// Waits for the round to reach its last state, then returns what it drew last.
  UiContent Settle() {
    runner->WaitForIdle();
    return backend.Last();
  }

  dazzle_updater::internal::UiStrings strings;
  RecordingBackend backend;
  ScriptedPort port;
  MemoryStore store;
  FakeClock clock;
  UiRunner* runner;
};

/// The answer a user who already agreed to automatic checks has left behind.
UiPreferences Answered(bool automatic_downloads = false) {
  UiPreferences preferences;
  preferences.automatic_checks_answered = true;
  preferences.automatic_checks = true;
  preferences.automatic_downloads = automatic_downloads;
  return preferences;
}

std::vector<std::string> ButtonLabels(const UiContent& content) {
  std::vector<std::string> labels;
  for (const dazzle_updater::internal::UiButton& button : content.buttons) {
    labels.push_back(button.label);
  }
  return labels;
}

}  // namespace

DAZZLE_TEST(updater_ui_preview_is_interactive_without_updater_or_preference_side_effects) {
  using namespace dazzle_updater::demo;
  Fixture fixture;
  auto& backend = fixture.backend;
  auto& runner = *fixture.runner;
  EXPECT_FALSE(ShowPreview(-1, runner));
  int index = 0;
  for (const auto& item : PreviewItems()) {
    EXPECT_TRUE(ShowPreview(index, runner));
    const auto frame = fixture.Settle();
    EXPECT_EQ(frame.state, item.state);
    EXPECT_TRUE(frame.closable);
    EXPECT_TRUE(!frame.heading.empty());
    EXPECT_TRUE(frame.notes_url.empty());
    const int draws = backend.Draws();
    EXPECT_TRUE(runner.CheckForUpdates());
    EXPECT_TRUE(runner.CheckForUpdatesInBackground());
    EXPECT_EQ(backend.Draws(), draws);
    if (frame.checkbox.visible) {
      backend.Send(UiEventKind::kCheckboxChanged, true);
      EXPECT_TRUE(backend.Last().checkbox.checked);
    }
    if (item.state == UiState::kDownloading) {
      EXPECT_EQ(frame.progress.determinate, std::string(item.variant) != "unknown-size");
    }
    if (item.state == UiState::kAvailable && !frame.checkbox.visible) {
      EXPECT_TRUE(frame.buttons.back().label.find(item.title) != std::string::npos);
    }
    if (item.state == UiState::kChecking || item.state == UiState::kDownloading ||
        item.state == UiState::kInstalling) {
      backend.Send(UiEventKind::kCancel);
    } else {
      backend.Send(UiEventKind::kPrimary);
    }
    if (item.state == UiState::kPermission) {
      EXPECT_EQ(backend.LastState(), UiState::kChecking);
    } else if (item.state == UiState::kAvailable && frame.checkbox.visible) {
      EXPECT_EQ(backend.LastState(), UiState::kDownloading);
      EXPECT_EQ(backend.Last().progress.fraction, 0.42);
    } else if (item.state == UiState::kReady || item.state == UiState::kDownloaded) {
      EXPECT_EQ(backend.LastState(), UiState::kInstalling);
      EXPECT_TRUE(backend.Last().closable);
    } else {
      EXPECT_FALSE(runner.IsVisible());
    }
    backend.Send(UiEventKind::kClose);
    EXPECT_FALSE(runner.IsVisible());
    ++index;
  }
  EXPECT_EQ(index, 30);
  EXPECT_FALSE(ShowPreview(index, runner));
  EXPECT_EQ(fixture.port.checks.load(), 0);
  EXPECT_EQ(fixture.port.downloads.load(), 0);
  EXPECT_EQ(fixture.port.installs.load(), 0);
  EXPECT_EQ(fixture.port.open_stores.load(), 0);
  EXPECT_EQ(fixture.port.cancels.load(), 0);
  EXPECT_EQ(backend.Quits(), 0);
  EXPECT_FALSE(fixture.Preferences().automatic_checks_answered);
  EXPECT_FALSE(fixture.Preferences().automatic_downloads);
  EXPECT_TRUE(fixture.Preferences().skipped_version.empty());
}

DAZZLE_TEST(updater_ui_preview_switches_variants_and_yields_to_real_rounds) {
  using namespace dazzle_updater::demo;
  Fixture fixture;
  auto& runner = *fixture.runner;
  auto& backend = fixture.backend;
  EXPECT_TRUE(ShowPreview(0, runner));
  EXPECT_TRUE(ShowPreview(1, runner));
  EXPECT_EQ(backend.Hides(), 1);
  backend.Send(UiEventKind::kCancel);
  EXPECT_FALSE(runner.IsVisible());

  fixture.store.Write(Answered());
  fixture.port.GateChecks();
  EXPECT_TRUE(runner.CheckForUpdatesInBackground());
  EXPECT_TRUE(fixture.port.AwaitCheckStarted());
  EXPECT_FALSE(ShowPreview(0, runner));
  fixture.port.Release();
  EXPECT_EQ(fixture.Settle().state, UiState::kAvailable);
  EXPECT_FALSE(ShowPreview(0, runner));
  backend.Send(UiEventKind::kSecondary);
  EXPECT_TRUE(ShowPreview(0, runner));
  backend.Send(UiEventKind::kClose);
  EXPECT_TRUE(fixture.Preferences().automatic_checks);
}

// --- a check the user asked for -----------------------------------------------------

DAZZLE_TEST(updater_ui_user_check_shows_checking_then_the_available_window) {
  Fixture fixture;
  fixture.port.notes = "Fixes a crash.";
  fixture.port.GateChecks();
  EXPECT_TRUE(fixture.runner->CheckForUpdates());
  EXPECT_EQ(fixture.backend.Draws(), 1);
  EXPECT_EQ(static_cast<int>(fixture.backend.LastState()), static_cast<int>(UiState::kChecking));

  fixture.port.Release();
  const UiContent content = fixture.Settle();
  EXPECT_EQ(static_cast<int>(content.state), static_cast<int>(UiState::kAvailable));
  EXPECT_EQ(static_cast<int>(content.window), static_cast<int>(UiWindow::kUpdateAvailable));
  EXPECT_EQ(content.window_title, "Test App Update");
  EXPECT_EQ(content.heading, "Update available for Test App");
  EXPECT_EQ(content.detail, "New version 1.2.3 · Current version 1.0.0");
  EXPECT_EQ(content.notes_markdown, "Fixes a crash.");
  EXPECT_TRUE(content.resizable);
  EXPECT_TRUE(content.checkbox.visible);  // automatic downloads are allowed, so it is offered
  EXPECT_FALSE(content.checkbox.checked);
  EXPECT_EQ(ButtonLabels(content).size(), static_cast<size_t>(3));
  EXPECT_EQ(content.buttons[0].label, "Skip This Version");
  EXPECT_EQ(content.buttons[1].label, "Later");
  EXPECT_EQ(content.buttons[2].label, "Install Update");
  EXPECT_TRUE(content.buttons[2].is_default);
}

DAZZLE_TEST(updater_ui_user_check_reports_being_up_to_date) {
  Fixture fixture;
  fixture.port.has_update = false;
  fixture.runner->CheckForUpdates();
  const UiContent content = fixture.Settle();
  EXPECT_EQ(static_cast<int>(content.state), static_cast<int>(UiState::kUpToDate));
  EXPECT_EQ(static_cast<int>(content.window), static_cast<int>(UiWindow::kUpdateStatus));
  EXPECT_EQ(content.window_title, "Software Update");
  EXPECT_EQ(content.detail, "Test App 1.0.0 is currently the newest version available.");
  EXPECT_EQ(content.buttons.size(), static_cast<size_t>(1));
  EXPECT_EQ(content.buttons[0].label, "OK");
}

DAZZLE_TEST(updater_ui_user_check_reports_the_error_that_failed) {
  Fixture fixture;
  fixture.port.check_ok = false;
  fixture.runner->CheckForUpdates();
  const UiContent content = fixture.Settle();
  EXPECT_EQ(static_cast<int>(content.state), static_cast<int>(UiState::kError));
  EXPECT_EQ(content.heading, "An error occurred while checking for updates.");
  EXPECT_EQ(content.detail,
            "Couldn’t connect to the update server. Check your internet connection and try again.");
  EXPECT_EQ(content.error_message, "the update server is unreachable");
  EXPECT_EQ(content.window_title, "Software Update");
  EXPECT_EQ(content.buttons[0].label, "OK");
}

DAZZLE_TEST(updater_ui_a_window_is_brought_to_the_front_instead_of_a_second_round) {
  Fixture fixture;
  fixture.runner->CheckForUpdates();
  fixture.Settle();
  EXPECT_EQ(fixture.port.checks.load(), 1);
  EXPECT_EQ(fixture.backend.Draws(), 2);  // Checking, then Available

  EXPECT_TRUE(fixture.runner->CheckForUpdates());
  EXPECT_EQ(fixture.port.checks.load(), 1);  // no new check
  EXPECT_EQ(fixture.backend.Fronts(), 1);
  EXPECT_EQ(fixture.backend.Draws(), 2);  // and nothing new drawn
}

DAZZLE_TEST(updater_ui_a_second_request_adopts_the_check_already_running) {
  Fixture fixture;
  fixture.store.Write(Answered());
  fixture.port.GateChecks();
  // A silent check first: it shows nothing, but it is running.
  EXPECT_TRUE(fixture.runner->CheckForUpdatesInBackground());
  EXPECT_TRUE(fixture.port.AwaitCheckStarted());
  EXPECT_EQ(fixture.backend.Draws(), 0);

  // The user asks while it runs: the window opens and adopts the answer.
  EXPECT_TRUE(fixture.runner->CheckForUpdates());
  EXPECT_EQ(static_cast<int>(fixture.backend.LastState()), static_cast<int>(UiState::kChecking));
  EXPECT_EQ(fixture.port.checks.load(), 1);

  fixture.port.Release();
  EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));
  EXPECT_EQ(fixture.port.checks.load(), 1);
}

// --- download and install -----------------------------------------------------------

DAZZLE_TEST(updater_ui_install_update_downloads_and_offers_to_restart) {
  Fixture fixture;
  fixture.port.size = 46000000;
  fixture.port.progress.store(0.5);
  fixture.runner->CheckForUpdates();
  fixture.Settle();

  fixture.backend.Send(UiEventKind::kPrimary);  // Install Update
  fixture.runner->WaitForIdle();

  const UiContent downloading = fixture.backend.Find(UiState::kDownloading);
  EXPECT_EQ(static_cast<int>(downloading.window), static_cast<int>(UiWindow::kUpdateStatus));
  EXPECT_EQ(downloading.window_title, "Test App Update");
  EXPECT_TRUE(downloading.progress.visible);
  EXPECT_TRUE(downloading.progress.determinate);
  EXPECT_EQ(downloading.progress.status_text, "23.0 MB of 46.0 MB");
  EXPECT_EQ(downloading.buttons[0].label, "Cancel");

  const UiContent ready = fixture.backend.Last();
  EXPECT_EQ(static_cast<int>(ready.state), static_cast<int>(UiState::kReady));
  EXPECT_EQ(ready.heading, "Ready to Install");
  EXPECT_EQ(ready.buttons[0].label, "Later");
  EXPECT_EQ(ready.buttons[1].label, "Install and Relaunch");
  EXPECT_EQ(fixture.port.downloads.load(), 1);
}

DAZZLE_TEST(updater_ui_install_and_relaunch_starts_the_installer_and_quits) {
  Fixture fixture;
  fixture.runner->CheckForUpdates();
  fixture.Settle();
  fixture.backend.Send(UiEventKind::kPrimary);
  fixture.Settle();  // Ready

  fixture.backend.Send(UiEventKind::kPrimary);  // Install and Relaunch
  fixture.runner->WaitForIdle();
  const UiContent installing = fixture.backend.Last();
  EXPECT_EQ(static_cast<int>(installing.state), static_cast<int>(UiState::kInstalling));
  EXPECT_EQ(installing.heading, "Installing…");
  EXPECT_FALSE(installing.closable);
  EXPECT_EQ(installing.buttons.size(), static_cast<size_t>(0));
  EXPECT_EQ(fixture.port.installs.load(), 1);
  EXPECT_EQ(fixture.backend.Quits(), 1);
}

DAZZLE_TEST(updater_ui_a_failed_install_is_reported_and_the_application_stays) {
  Fixture fixture;
  fixture.port.install_ok = false;
  fixture.runner->CheckForUpdates();
  fixture.Settle();
  fixture.backend.Send(UiEventKind::kPrimary);  // download
  fixture.Settle();                             // Ready
  fixture.backend.Send(UiEventKind::kPrimary);  // install
  const UiContent content = fixture.Settle();
  EXPECT_EQ(static_cast<int>(content.state), static_cast<int>(UiState::kError));
  EXPECT_EQ(content.heading, "An error occurred while installing the update.");
  EXPECT_EQ(fixture.backend.Quits(), 0);
}

DAZZLE_TEST(updater_ui_a_failed_download_is_reported) {
  Fixture fixture;
  fixture.port.download_ok = false;
  fixture.runner->CheckForUpdates();
  fixture.Settle();
  fixture.backend.Send(UiEventKind::kPrimary);
  const UiContent content = fixture.Settle();
  EXPECT_EQ(static_cast<int>(content.state), static_cast<int>(UiState::kError));
  EXPECT_EQ(content.heading, "An error occurred while downloading the update.");
  EXPECT_EQ(fixture.backend.Quits(), 0);
}

DAZZLE_TEST(updater_ui_closing_the_window_while_downloading_cancels_the_download) {
  Fixture fixture;
  fixture.port.size = 1000;
  fixture.port.GateDownloads();
  fixture.runner->CheckForUpdates();
  fixture.Settle();
  fixture.backend.Send(UiEventKind::kPrimary);  // Install Update
  EXPECT_TRUE(fixture.port.AwaitDownloadStarted());
  EXPECT_EQ(static_cast<int>(fixture.backend.LastState()), static_cast<int>(UiState::kDownloading));

  fixture.backend.Send(UiEventKind::kCancel);  // closing the window means cancelling
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.port.cancels.load(), 1);
  EXPECT_EQ(fixture.backend.Hides(), 1);
  EXPECT_FALSE(fixture.runner->IsVisible());
  // A download the user stopped is not an error.
  EXPECT_FALSE(fixture.backend.Saw(UiState::kError));
}

DAZZLE_TEST(updater_ui_later_on_ready_keeps_the_package_for_the_process) {
  Fixture fixture;
  fixture.runner->CheckForUpdates();
  fixture.Settle();
  fixture.backend.Send(UiEventKind::kPrimary);  // download
  fixture.Settle();                             // Ready

  fixture.backend.Send(UiEventKind::kSecondary);  // Later
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.backend.Hides(), 1);

  const int checks = fixture.port.checks.load();
  fixture.runner->CheckForUpdates();
  const UiContent content = fixture.Settle();
  EXPECT_EQ(static_cast<int>(content.state), static_cast<int>(UiState::kDownloaded));
  EXPECT_EQ(content.heading, "Update downloaded for Test App");
  EXPECT_EQ(content.detail, "Install version 1.2.3 and relaunch now?");
  EXPECT_EQ(content.buttons[2].label, "Install and Relaunch");
  EXPECT_EQ(fixture.port.checks.load(), checks);  // shown without checking again
}

// --- skipping -----------------------------------------------------------------------

DAZZLE_TEST(updater_ui_skip_remembers_the_version_and_closes_the_window) {
  Fixture fixture;
  fixture.runner->CheckForUpdates();
  fixture.Settle();
  fixture.backend.Send(UiEventKind::kSkip);
  fixture.runner->WaitForIdle();

  EXPECT_EQ(fixture.Preferences().skipped_version, "1.2.3");
  EXPECT_EQ(fixture.backend.Hides(), 1);
  EXPECT_FALSE(fixture.runner->IsVisible());
}

DAZZLE_TEST(updater_ui_a_user_check_shows_a_skipped_version_anyway) {
  Fixture fixture;
  UiPreferences preferences = Answered();
  preferences.skipped_version = "1.2.3";
  fixture.store.Write(preferences);

  fixture.runner->CheckForUpdates();
  EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));
}

DAZZLE_TEST(updater_ui_a_silent_check_hides_the_version_the_user_skipped) {
  Fixture fixture;
  UiPreferences preferences = Answered();
  preferences.skipped_version = "1.2.3";
  fixture.store.Write(preferences);

  EXPECT_TRUE(fixture.runner->CheckForUpdatesInBackground());
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.backend.Draws(), 0);
  EXPECT_EQ(fixture.Preferences().skipped_version, "1.2.3");
}

DAZZLE_TEST(updater_ui_a_newer_version_clears_the_skip) {
  Fixture fixture;
  UiPreferences preferences = Answered();
  preferences.skipped_version = "1.2.2";
  fixture.store.Write(preferences);

  fixture.runner->CheckForUpdatesInBackground();
  EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));
  EXPECT_EQ(fixture.Preferences().skipped_version, "");
}

DAZZLE_TEST(updater_ui_skipping_a_downloaded_update_drops_it) {
  Fixture fixture;
  fixture.store.Write(Answered(/*automatic_downloads=*/true));
  fixture.runner->CheckForUpdatesInBackground();
  EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kDownloaded));

  fixture.backend.Send(UiEventKind::kSkip);
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.Preferences().skipped_version, "1.2.3");

  // The package is still in Updater's cache, but this module stops offering it: the next
  // check is a check, not the window it left behind. The check is held on the port, so the
  // window the check opens is the one drawn when this line runs — the worker would
  // otherwise be free to finish and draw the Available window first.
  fixture.port.GateChecks();
  fixture.runner->CheckForUpdates();
  EXPECT_EQ(static_cast<int>(fixture.backend.LastState()), static_cast<int>(UiState::kChecking));
  fixture.port.Release();
  EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));
}

// --- silent checks ------------------------------------------------------------------

DAZZLE_TEST(updater_ui_a_silent_check_shows_nothing_when_there_is_no_update) {
  Fixture fixture;
  fixture.store.Write(Answered());
  fixture.port.has_update = false;
  EXPECT_TRUE(fixture.runner->CheckForUpdatesInBackground());
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.backend.Draws(), 0);
}

DAZZLE_TEST(updater_ui_a_silent_check_shows_nothing_when_it_fails) {
  Fixture fixture;
  fixture.store.Write(Answered());
  fixture.port.check_ok = false;
  fixture.runner->CheckForUpdatesInBackground();
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.backend.Draws(), 0);
}

DAZZLE_TEST(updater_ui_a_silent_check_does_nothing_when_the_user_said_no) {
  Fixture fixture;
  UiPreferences preferences;
  preferences.automatic_checks_answered = true;
  preferences.automatic_checks = false;
  fixture.store.Write(preferences);

  EXPECT_TRUE(fixture.runner->CheckForUpdatesInBackground());
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.port.checks.load(), 0);
  EXPECT_EQ(fixture.backend.Draws(), 0);
}

DAZZLE_TEST(updater_ui_a_silent_check_asks_before_the_first_one) {
  Fixture fixture;
  EXPECT_TRUE(fixture.runner->CheckForUpdatesInBackground());
  const UiContent content = fixture.backend.Last();
  EXPECT_EQ(static_cast<int>(content.state), static_cast<int>(UiState::kPermission));
  EXPECT_EQ(static_cast<int>(content.window), static_cast<int>(UiWindow::kUpdatePermission));
  EXPECT_EQ(content.window_title, "Software Update");
  EXPECT_EQ(content.heading, "Check for updates automatically?");
  EXPECT_EQ(content.detail,
            "Test App can check for new versions automatically. You can always check for updates "
            "manually from the Test App menu.");
  EXPECT_TRUE(content.checkbox.visible);
  EXPECT_FALSE(content.checkbox.checked);
  EXPECT_EQ(content.checkbox.label, "Automatically download and install updates");
  EXPECT_EQ(content.buttons[0].label, "Don’t Check");
  EXPECT_EQ(content.buttons[1].label, "Check Automatically");
  EXPECT_EQ(fixture.port.checks.load(), 0);  // nothing was checked yet

  // Check Automatically: the answer is stored and the check it was asked before runs.
  fixture.backend.Send(UiEventKind::kPrimary);
  const UiContent available = fixture.Settle();
  EXPECT_EQ(static_cast<int>(available.state), static_cast<int>(UiState::kAvailable));
  EXPECT_EQ(fixture.port.checks.load(), 1);
  const UiPreferences preferences = fixture.Preferences();
  EXPECT_TRUE(preferences.automatic_checks_answered);
  EXPECT_TRUE(preferences.automatic_checks);
  EXPECT_FALSE(preferences.automatic_downloads);
}

DAZZLE_TEST(updater_ui_dont_check_and_close_turn_silent_checks_off) {
  for (const auto answer : {UiEventKind::kSecondary, UiEventKind::kClose}) {
    Fixture fixture;
    fixture.runner->CheckForUpdatesInBackground();
    fixture.backend.Send(answer);
    fixture.runner->WaitForIdle();

    const UiPreferences preferences = fixture.Preferences();
    EXPECT_TRUE(preferences.automatic_checks_answered);
    EXPECT_FALSE(preferences.automatic_checks);
    EXPECT_EQ(fixture.port.checks.load(), 0);
    EXPECT_FALSE(fixture.runner->IsAutomaticChecksEnabled());

    // The next silent check does nothing at all.
    fixture.runner->CheckForUpdatesInBackground();
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.port.checks.load(), 0);
    EXPECT_EQ(fixture.backend.Draws(), 1);  // only the question that was asked
  }
}

DAZZLE_TEST(updater_ui_the_permission_prompt_keeps_the_automatic_downloads_answer) {
  Fixture fixture;
  fixture.runner->CheckForUpdatesInBackground();
  fixture.backend.Send(UiEventKind::kCheckboxChanged, true);
  fixture.backend.Send(UiEventKind::kPrimary);
  fixture.Settle();
  EXPECT_TRUE(fixture.Preferences().automatic_downloads);
  EXPECT_TRUE(fixture.runner->IsAutomaticDownloadsEnabled());
}

DAZZLE_TEST(updater_ui_automatic_downloads_fetch_before_the_user_is_told) {
  Fixture fixture;
  fixture.store.Write(Answered(/*automatic_downloads=*/true));
  fixture.runner->CheckForUpdatesInBackground();

  const UiContent content = fixture.Settle();
  EXPECT_EQ(static_cast<int>(content.state), static_cast<int>(UiState::kDownloaded));
  EXPECT_EQ(static_cast<int>(content.window), static_cast<int>(UiWindow::kUpdateAvailable));
  EXPECT_EQ(content.heading, "Update downloaded for Test App");
  EXPECT_EQ(content.buttons[2].label, "Install and Relaunch");
  EXPECT_EQ(fixture.port.downloads.load(), 1);
  EXPECT_EQ(fixture.backend.Draws(), 1);  // the download in between showed nothing
  EXPECT_TRUE(fixture.runner->IsVisible());
}

DAZZLE_TEST(updater_ui_a_user_check_during_a_silent_download_shows_its_progress) {
  Fixture fixture;
  fixture.store.Write(Answered(/*automatic_downloads=*/true));
  fixture.port.size = 1000;
  fixture.port.GateDownloads();
  fixture.runner->CheckForUpdatesInBackground();
  EXPECT_TRUE(fixture.port.AwaitDownloadStarted());
  EXPECT_EQ(fixture.backend.Draws(), 0);  // so far the user has seen nothing
  EXPECT_EQ(fixture.port.checks.load(), 1);

  // The user asks now: the window shows the download that is already running.
  EXPECT_TRUE(fixture.runner->CheckForUpdates());
  EXPECT_EQ(static_cast<int>(fixture.backend.LastState()), static_cast<int>(UiState::kDownloading));
  EXPECT_EQ(fixture.port.checks.load(), 1);  // no second check
  EXPECT_EQ(fixture.port.downloads.load(), 1);

  fixture.port.ReleaseDownload();
  EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kDownloaded));
}

DAZZLE_TEST(updater_ui_a_silent_check_waits_for_the_silent_download_before_it) {
  Fixture fixture;
  fixture.store.Write(Answered(/*automatic_downloads=*/true));
  fixture.port.GateDownloads();
  fixture.runner->CheckForUpdatesInBackground();
  EXPECT_TRUE(fixture.port.AwaitDownloadStarted());

  EXPECT_TRUE(fixture.runner->CheckForUpdatesInBackground());
  // Nothing new was started: the round already has a download running, and the call
  // returns without waiting for it.
  EXPECT_EQ(fixture.port.checks.load(), 1);
  EXPECT_EQ(fixture.port.downloads.load(), 1);
  fixture.port.ReleaseDownload();
  fixture.runner->WaitForIdle();
}

DAZZLE_TEST(updater_ui_a_failed_silent_download_shows_nothing) {
  Fixture fixture;
  fixture.store.Write(Answered(/*automatic_downloads=*/true));
  fixture.port.download_ok = false;
  fixture.runner->CheckForUpdatesInBackground();
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.backend.Draws(), 0);
}

DAZZLE_TEST(updater_ui_a_silent_check_does_nothing_while_a_window_is_up) {
  Fixture fixture;
  fixture.store.Write(Answered());
  fixture.runner->CheckForUpdates();
  fixture.Settle();
  const int draws = fixture.backend.Draws();

  EXPECT_TRUE(fixture.runner->CheckForUpdatesInBackground());
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.backend.Draws(), draws);
  EXPECT_EQ(fixture.port.checks.load(), 1);
}

// --- what the application controls --------------------------------------------------

DAZZLE_TEST(updater_ui_the_application_can_turn_automatic_checks_on) {
  Fixture fixture;
  EXPECT_FALSE(fixture.runner->IsAutomaticChecksEnabled());
  fixture.runner->SetAutomaticChecksEnabled(true);
  EXPECT_TRUE(fixture.runner->IsAutomaticChecksEnabled());

  // Answered by the application: the silent check runs without asking.
  fixture.runner->CheckForUpdatesInBackground();
  EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));
  EXPECT_EQ(fixture.port.checks.load(), 1);
  EXPECT_FALSE(fixture.backend.Saw(UiState::kPermission));
}

DAZZLE_TEST(updater_ui_the_application_can_refuse_automatic_downloads) {
  Fixture fixture;
  fixture.runner->SetAutomaticDownloadsAllowed(false);
  EXPECT_FALSE(fixture.runner->IsAutomaticDownloadsAllowed());
  fixture.runner->SetAutomaticDownloadsEnabled(true);
  // The application's refusal wins over what the user asked for.
  EXPECT_FALSE(fixture.runner->IsAutomaticDownloadsEnabled());

  fixture.runner->CheckForUpdates();
  const UiContent content = fixture.Settle();
  EXPECT_EQ(static_cast<int>(content.state), static_cast<int>(UiState::kAvailable));
  EXPECT_FALSE(content.checkbox.visible);  // nothing to tick in the first place
}

DAZZLE_TEST(updater_ui_a_silent_check_does_not_download_when_the_application_refuses) {
  Fixture fixture;
  fixture.runner->SetAutomaticDownloadsAllowed(false);
  fixture.store.Write(Answered(/*automatic_downloads=*/true));

  fixture.runner->CheckForUpdatesInBackground();
  const UiContent content = fixture.Settle();
  EXPECT_EQ(static_cast<int>(content.state), static_cast<int>(UiState::kAvailable));
  EXPECT_FALSE(content.checkbox.visible);
  EXPECT_EQ(fixture.port.downloads.load(), 0);
}

DAZZLE_TEST(updater_ui_a_platform_without_windows_answers_false_and_shows_nothing) {
  Fixture fixture;
  fixture.backend.available = false;
  EXPECT_FALSE(fixture.runner->CheckForUpdates());
  EXPECT_FALSE(fixture.runner->CheckForUpdatesInBackground());
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.backend.Draws(), 0);
  EXPECT_EQ(fixture.port.checks.load(), 0);
}

DAZZLE_TEST(updater_ui_the_app_name_defaults_to_the_platform) {
  Fixture fixture;
  EXPECT_EQ(fixture.runner->GetAppName(), "Test App");
  fixture.runner->SetAppName("");
  EXPECT_EQ(fixture.runner->GetAppName(), dazzle_updater::AppNameFromPlatform());
}

DAZZLE_TEST(updater_ui_accent_is_validated_and_independent_of_preferences) {
  Fixture fixture;
  EXPECT_EQ(fixture.runner->GetAccentColor(), "");
  fixture.runner->SetAccentColor("#a3B4c5");
  fixture.runner->ResetPreferences();
  for (const auto* invalid : {"#abc", "123456", "#11223344", "#12345g", " #112233", "#abc;{}"}) {
    fixture.runner->SetAccentColor(invalid);
    EXPECT_EQ(fixture.runner->GetAccentColor(), "#a3B4c5");
  }
  fixture.runner->CheckForUpdatesInBackground();
  EXPECT_EQ(fixture.backend.Last().accent_color, "#a3B4c5");
  fixture.backend.Send(UiEventKind::kSecondary);
  fixture.runner->SetAccentColor("");
  EXPECT_EQ(fixture.runner->GetAccentColor(), "");
  fixture.runner->CheckForUpdates();
  EXPECT_EQ(fixture.Settle().accent_color, "");
}

DAZZLE_TEST(updater_ui_live_accent_does_not_restart_or_redraw_a_check) {
  Fixture fixture;
  fixture.port.GateChecks();
  fixture.runner->SetAccentColor("#000000");
  fixture.runner->CheckForUpdates();
  EXPECT_EQ(fixture.backend.Last().accent_color, "#000000");
  fixture.runner->SetAccentColor("#ffffff");
  fixture.runner->SetAccentColor("#ffffff");
  fixture.runner->SetAccentColor("invalid");
  EXPECT_EQ(fixture.backend.Accents(), std::vector<std::string>{"#ffffff"});
  EXPECT_EQ(fixture.backend.Draws(), 1);
  fixture.port.Release();
  EXPECT_EQ(fixture.Settle().accent_color, "#ffffff");
  EXPECT_EQ(fixture.port.checks.load(), 1);

  fixture.runner->SetAccentColor("");
  EXPECT_EQ(fixture.backend.Accents(), (std::vector<std::string>{"#ffffff", ""}));
  EXPECT_EQ(fixture.backend.Draws(), 2);
  EXPECT_EQ(fixture.backend.Fronts(), 0);
  EXPECT_EQ(fixture.backend.Hides(), 0);
  fixture.backend.Send(UiEventKind::kPrimary);
  EXPECT_EQ(fixture.Settle().accent_color, "");
  EXPECT_EQ(fixture.port.downloads.load(), 1);
  fixture.backend.Send(UiEventKind::kSecondary);
  fixture.runner->SetAccentColor("#112233");
  EXPECT_EQ(fixture.backend.Accents().size(), static_cast<size_t>(2));
}

DAZZLE_TEST(updater_ui_accent_channels_and_foreground_contrast) {
  using dazzle_updater::internal::HexChannel;
  using dazzle_updater::internal::IsHexDark;
  using dazzle_updater::internal::MixHex;
  using dazzle_updater::internal::UseBlackOnAccent;
  EXPECT_EQ(HexChannel("#0aFf80", 0), 10);
  EXPECT_EQ(HexChannel("#0aFf80", 1), 255);
  EXPECT_EQ(HexChannel("#0aFf80", 2), 128);
  EXPECT_TRUE(UseBlackOnAccent("#ffff00"));
  EXPECT_FALSE(UseBlackOnAccent("#0000ff"));
  EXPECT_TRUE(IsHexDark("#1E1E2E"));
  EXPECT_FALSE(IsHexDark("#FDF6E3"));
  EXPECT_EQ(MixHex("#000000", "#ffffff", 0.5), "#808080");
}

DAZZLE_TEST(updater_ui_appearance_is_validated_and_independent_of_preferences) {
  Fixture fixture;
  EXPECT_EQ(fixture.runner->GetAppearance(), "system");
  fixture.runner->SetAppearance("dark");
  fixture.runner->ResetPreferences();
  EXPECT_EQ(fixture.runner->GetAppearance(), "dark");
  for (const auto* invalid : {"DARK", "Light", "auto", "invalid", " dark"}) {
    fixture.runner->SetAppearance(invalid);
    EXPECT_EQ(fixture.runner->GetAppearance(), "dark");
  }
  fixture.runner->CheckForUpdatesInBackground();
  EXPECT_EQ(fixture.backend.Last().appearance, "dark");
  fixture.backend.Send(UiEventKind::kSecondary);
  fixture.runner->SetAppearance("light");
  EXPECT_EQ(fixture.runner->GetAppearance(), "light");
  fixture.runner->SetAppearance("");
  EXPECT_EQ(fixture.runner->GetAppearance(), "system");
  fixture.runner->CheckForUpdates();
  EXPECT_EQ(fixture.Settle().appearance, "");
}

DAZZLE_TEST(updater_ui_live_appearance_does_not_restart_or_redraw_a_check) {
  Fixture fixture;
  fixture.port.GateChecks();
  fixture.runner->SetAppearance("light");
  fixture.runner->CheckForUpdates();
  EXPECT_EQ(fixture.backend.Last().appearance, "light");
  fixture.runner->SetAppearance("dark");
  fixture.runner->SetAppearance("dark");
  fixture.runner->SetAppearance("invalid");
  EXPECT_EQ(fixture.backend.Appearances(), std::vector<std::string>{"dark"});
  EXPECT_EQ(fixture.backend.Draws(), 1);
  fixture.port.Release();
  EXPECT_EQ(fixture.Settle().appearance, "dark");
  EXPECT_EQ(fixture.port.checks.load(), 1);

  fixture.runner->SetAppearance("system");
  EXPECT_EQ(fixture.backend.Appearances(), (std::vector<std::string>{"dark", ""}));
  EXPECT_EQ(fixture.backend.Draws(), 2);
  EXPECT_EQ(fixture.backend.Fronts(), 0);
  EXPECT_EQ(fixture.backend.Hides(), 0);
  fixture.backend.Send(UiEventKind::kPrimary);
  EXPECT_EQ(fixture.Settle().appearance, "");
  EXPECT_EQ(fixture.port.downloads.load(), 1);
  fixture.backend.Send(UiEventKind::kSecondary);
  fixture.runner->SetAppearance("light");
  EXPECT_EQ(fixture.backend.Appearances().size(), static_cast<size_t>(2));
}

DAZZLE_TEST(updater_ui_background_color_is_validated_and_independent_of_preferences) {
  Fixture fixture;
  EXPECT_EQ(fixture.runner->GetBackgroundColor(), "");
  fixture.runner->SetBackgroundColor("#1e1E2e");
  fixture.runner->ResetPreferences();
  for (const auto* invalid : {"#abc", "123456", "#11223344", "#12345g", " #112233", "#abc;{}"}) {
    fixture.runner->SetBackgroundColor(invalid);
    EXPECT_EQ(fixture.runner->GetBackgroundColor(), "#1e1E2e");
  }
  fixture.runner->CheckForUpdatesInBackground();
  EXPECT_EQ(fixture.backend.Last().background_color, "#1e1E2e");
  fixture.backend.Send(UiEventKind::kSecondary);
  fixture.runner->SetBackgroundColor("");
  EXPECT_EQ(fixture.runner->GetBackgroundColor(), "");
  fixture.runner->CheckForUpdates();
  EXPECT_EQ(fixture.Settle().background_color, "");
}

DAZZLE_TEST(updater_ui_live_background_color_does_not_restart_or_redraw_a_check) {
  Fixture fixture;
  fixture.port.GateChecks();
  fixture.runner->SetBackgroundColor("#1E1E2E");
  fixture.runner->CheckForUpdates();
  EXPECT_EQ(fixture.backend.Last().background_color, "#1E1E2E");
  fixture.runner->SetBackgroundColor("#FDF6E3");
  fixture.runner->SetBackgroundColor("#FDF6E3");
  fixture.runner->SetBackgroundColor("invalid");
  EXPECT_EQ(fixture.backend.BackgroundColors(), std::vector<std::string>{"#FDF6E3"});
  EXPECT_EQ(fixture.backend.Draws(), 1);
  fixture.port.Release();
  EXPECT_EQ(fixture.Settle().background_color, "#FDF6E3");
  EXPECT_EQ(fixture.port.checks.load(), 1);

  fixture.runner->SetBackgroundColor("");
  EXPECT_EQ(fixture.backend.BackgroundColors(), (std::vector<std::string>{"#FDF6E3", ""}));
  EXPECT_EQ(fixture.backend.Draws(), 2);
  EXPECT_EQ(fixture.backend.Fronts(), 0);
  EXPECT_EQ(fixture.backend.Hides(), 0);
  fixture.backend.Send(UiEventKind::kPrimary);
  EXPECT_EQ(fixture.Settle().background_color, "");
  EXPECT_EQ(fixture.port.downloads.load(), 1);
  fixture.backend.Send(UiEventKind::kSecondary);
  fixture.runner->SetBackgroundColor("#242424");
  EXPECT_EQ(fixture.backend.BackgroundColors().size(), static_cast<size_t>(2));
}

DAZZLE_TEST(updater_ui_store_update_opens_store_only_on_click_and_never_downloads_or_installs) {
  struct StoreCase {
    const char* distribution;
    const char* button_label;
  };
  const StoreCase cases[] = {
      {"appstore", "Update in App Store"},
      {"msstore", "Update in Microsoft Store"},
      {"testflight", "View in TestFlight"},
  };

  for (const StoreCase& store_case : cases) {
    Fixture fixture;
    fixture.port.distribution = store_case.distribution;
    fixture.port.update_distribution = store_case.distribution;
    fixture.port.update_action = "open-store";
    fixture.port.version = "1.1.0";
    fixture.port.display_version = "1.1.0";
    fixture.port.notes = "Store release notes";

    // Background check with automatic downloads enabled must NEVER download or auto-open store.
    fixture.runner->SetAutomaticChecksEnabled(true);
    fixture.runner->SetAutomaticDownloadsEnabled(true);
    EXPECT_TRUE(fixture.runner->CheckForUpdatesInBackground());
    const UiContent available = fixture.Settle();
    EXPECT_EQ(static_cast<int>(available.state), static_cast<int>(UiState::kAvailable));
    EXPECT_EQ(available.buttons[2].label, std::string(store_case.button_label));
    EXPECT_FALSE(available.checkbox.visible);
    EXPECT_EQ(fixture.port.downloads.load(), 0);
    EXPECT_EQ(fixture.port.installs.load(), 0);
    EXPECT_EQ(fixture.port.open_stores.load(), 0);

    // Clicking Later closes without opening store.
    fixture.backend.Send(UiEventKind::kSecondary);
    EXPECT_FALSE(fixture.runner->IsVisible());
    EXPECT_EQ(fixture.port.open_stores.load(), 0);

    // Manual check -> click store button -> opens store, closes window, does NOT quit or install.
    EXPECT_TRUE(fixture.runner->CheckForUpdates());
    fixture.Settle();
    fixture.backend.Send(UiEventKind::kPrimary);
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.port.open_stores.load(), 1);
    EXPECT_EQ(fixture.port.downloads.load(), 0);
    EXPECT_EQ(fixture.port.installs.load(), 0);
    EXPECT_EQ(fixture.backend.Quits(), 0);
    EXPECT_FALSE(fixture.runner->IsVisible());

    // Store open failure shows Error window with store error step.
    fixture.port.open_store_ok = false;
    fixture.port.error_code = "store-open";
    fixture.port.error_message = "no app registered";
    EXPECT_TRUE(fixture.runner->CheckForUpdates());
    fixture.Settle();
    fixture.backend.Send(UiEventKind::kPrimary);
    const UiContent err = fixture.Settle();
    EXPECT_EQ(static_cast<int>(err.state), static_cast<int>(UiState::kError));
    EXPECT_EQ(err.heading, std::string("An error occurred while opening the store."));
    EXPECT_EQ(fixture.port.downloads.load(), 0);
    EXPECT_EQ(fixture.port.installs.load(), 0);
  }
}

#ifdef DAZZLE_STORE_ONLY
// Only the windows and URL opener are simulated. The worker calls the real Updater,
// NSURLSession and index parser for both manual and authorized background checks.
DAZZLE_TEST(macos_store_build_checks_only_the_index_and_waits_for_confirmation) {
  using namespace dazzle_updater;
  EXPECT_FALSE(SystemSupportsDownload());
  EXPECT_FALSE(SystemSupportsInstall());
  EXPECT_TRUE(SystemSupportedInstallFormats().empty());
  UpdaterUI::GetInstance().SetAutomaticDownloadsAllowed(true);
  EXPECT_FALSE(UpdaterUI::GetInstance().IsAutomaticDownloadsAllowed());

  auto& updater = Updater::GetInstance();
  auto& index = ReleaseIndexSource::GetInstance();
  updater.SetCurrentVersion("1.0.0+25");
  updater.SetTestFlightBuildComparisonEnabled(true);
  updater.SetDistribution("appstore");
  EXPECT_FALSE(updater.CheckForUpdates());
  EXPECT_EQ(updater.GetErrorCode(), std::string("invalid-index"));

  const char* url = std::getenv("DAZZLE_STORE_TEST_URL");
  EXPECT_TRUE(url != nullptr);
  if (!url) return;
  index.SetUrl(url);
  index.SetAcceptLanguage("zh-Hans");
  const auto transfer = HttpClient::GetInstance().Get(url, "/dev/null", HttpProgress());
  EXPECT_FALSE(transfer.ok);
  EXPECT_EQ(transfer.error_code, std::string("unsupported-platform"));

  for (const std::string distribution : {"appstore", "testflight"}) {
    const bool beta = distribution == "testflight";
    updater.SetDistribution(distribution);
    updater.SetStoreAppId(beta ? "AbCdEf12" : "6448123456");
    std::vector<std::string> opened;
    SetExternalUrlOpenerForTesting([&](const std::string& target, std::string*, std::string*) {
      opened.push_back(target);
      return true;
    });
    MemoryStore prefs;
    RecordingBackend backend;
    UiRunner runner(backend, internal::GetUpdaterPort(), prefs, internal::UiStringsFor({"en"}));
    EXPECT_TRUE(runner.CheckForUpdatesInBackground());
    EXPECT_TRUE(backend.LastState() == UiState::kPermission);
    EXPECT_FALSE(backend.Last().checkbox.visible);
    backend.Send(UiEventKind::kPrimary);
    runner.WaitForIdle();
    EXPECT_TRUE(prefs.Read().automatic_checks);
    EXPECT_TRUE(backend.LastState() == UiState::kAvailable);
    EXPECT_FALSE(backend.Last().checkbox.visible);
    EXPECT_EQ(backend.Last().detail,
              beta ? "New version 1.0.0+26 · Current version 1.0.0+25"
                   : "New version 2.0 · Current version 1.0.0");
    EXPECT_TRUE(opened.empty());
    backend.Send(UiEventKind::kSecondary);

    EXPECT_TRUE(runner.CheckForUpdates());
    runner.WaitForIdle();
    EXPECT_TRUE(backend.LastState() == UiState::kAvailable);
    EXPECT_EQ(updater.GetUpdateAction(), std::string("open-store"));
    EXPECT_EQ(updater.GetUpdateVersion(), std::string(beta ? "1.0.0+26" : "2.0"));
    EXPECT_EQ(updater.GetUpdateSize(), 0);
    EXPECT_TRUE(opened.empty());
    backend.Send(UiEventKind::kPrimary);
    runner.WaitForIdle();
    EXPECT_EQ(opened, std::vector<std::string>{beta ? "itms-beta://testflight.apple.com/join/AbCdEf12"
                                                  : "macappstore://apps.apple.com/app/id6448123456"});
    EXPECT_EQ(backend.Quits(), 0);
    EXPECT_FALSE(updater.DownloadUpdate());
    EXPECT_FALSE(updater.InstallUpdate());
    EXPECT_FALSE(updater.IsUpdateDownloaded());
    SetExternalUrlOpenerForTesting({});
  }
  for (const char* invalid : {"", "standalone", "msstore"}) {
    updater.SetDistribution(invalid);
    EXPECT_FALSE(updater.CheckForUpdates());
    EXPECT_EQ(updater.GetErrorCode(), std::string("invalid-distribution"));
    EXPECT_FALSE(updater.IsUpdateAvailable());
    EXPECT_FALSE(updater.OpenUpdateStore());
    EXPECT_FALSE(updater.DownloadUpdate());
    EXPECT_FALSE(updater.InstallUpdate());
  }
}
#endif

// The unbundled test host has no Apple distribution signature. Verification must
// fail before a source can see even an invalid URL or a missing host target.
DAZZLE_TEST(apple_auto_unknown_origin_is_silent_in_background_and_visible_on_request) {
  using namespace dazzle_updater;
  if (!SystemSupportsCheck()) {
    return;
  }
  auto& updater = Updater::GetInstance();
  updater.SetSource("");
  ReleaseIndexSource::GetInstance().SetUrl("");
  updater.SetCurrentVersion("1.0");
  updater.SetDistribution("apple-auto");
  updater.SetStoreAppId("6448123456");
  updater.SetTestFlightInviteCode("AbCdEf12");
  MemoryStore prefs;
  RecordingBackend backend;
  UiRunner runner(backend, internal::GetUpdaterPort(), prefs, internal::UiStringsFor({"en"}));
  runner.SetAutomaticChecksEnabled(true);
  runner.SetAutomaticDownloadsEnabled(true);
  EXPECT_TRUE(runner.CheckForUpdatesInBackground());
  runner.WaitForIdle();
  EXPECT_EQ(backend.Draws(), 0);
  EXPECT_EQ(updater.GetErrorCode(), std::string("unknown-distribution"));
  EXPECT_TRUE(updater.GetResolvedDistribution().empty());

  EXPECT_TRUE(runner.CheckForUpdates());
  runner.WaitForIdle();
  EXPECT_TRUE(backend.LastState() == UiState::kError);
  EXPECT_EQ(backend.Last().heading, std::string("An error occurred while checking for updates."));
  EXPECT_TRUE(backend.Last().detail.find("TestFlight") != std::string::npos);
  EXPECT_FALSE(updater.IsUpdateAvailable());
  EXPECT_FALSE(updater.DownloadUpdate());
  EXPECT_FALSE(updater.InstallUpdate());
  EXPECT_FALSE(updater.OpenUpdateStore());
  updater.SetDistribution("");
  updater.SetStoreAppId("");
  updater.SetTestFlightInviteCode("");
  updater.SetCurrentVersion("");
}

// --- scheduled checks, backoff, jitter, snooze & clock safety -----------------------

DAZZLE_TEST(updater_ui_check_interval_defaults_clamping_persistence_and_reset) {
  Fixture fixture;
  EXPECT_EQ(fixture.runner->GetUpdateCheckInterval(),
            dazzle_updater::kDefaultUpdateCheckIntervalSeconds);
  EXPECT_EQ(fixture.Preferences().check_interval_seconds, 0);

  // Below minimum is clamped to 1 hour.
  fixture.runner->SetUpdateCheckInterval(60);
  EXPECT_EQ(fixture.runner->GetUpdateCheckInterval(),
            dazzle_updater::kMinUpdateCheckIntervalSeconds);
  EXPECT_EQ(fixture.Preferences().check_interval_seconds,
            dazzle_updater::kMinUpdateCheckIntervalSeconds);

  // Negative values are ignored and leave the previous value intact.
  fixture.runner->SetUpdateCheckInterval(-100);
  EXPECT_EQ(fixture.runner->GetUpdateCheckInterval(),
            dazzle_updater::kMinUpdateCheckIntervalSeconds);

  // Above maximum is clamped to 365 days.
  fixture.runner->SetUpdateCheckInterval(dazzle_updater::kMaxUpdateCheckIntervalSeconds * 10);
  EXPECT_EQ(fixture.runner->GetUpdateCheckInterval(),
            dazzle_updater::kMaxUpdateCheckIntervalSeconds);

  // Valid custom interval persists.
  fixture.runner->SetUpdateCheckInterval(7200);
  EXPECT_EQ(fixture.runner->GetUpdateCheckInterval(), 7200);
  EXPECT_EQ(fixture.Preferences().check_interval_seconds, 7200);

  // Zero restores default (24h).
  fixture.runner->SetUpdateCheckInterval(0);
  EXPECT_EQ(fixture.runner->GetUpdateCheckInterval(),
            dazzle_updater::kDefaultUpdateCheckIntervalSeconds);
  EXPECT_EQ(fixture.Preferences().check_interval_seconds, 0);

  // ResetPreferences clears interval, timestamps, backoff and snooze cleanly.
  fixture.runner->SetUpdateCheckInterval(7200);
  fixture.runner->SetAutomaticChecksEnabled(true);
  fixture.port.has_update = false;
  EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.runner->GetLastUpdateCheckTime(), fixture.clock.WallNowSeconds());
  fixture.runner->SnoozeUpdateReminder(3600);
  EXPECT_TRUE(fixture.runner->GetSnoozeUntil() > 0);

  fixture.runner->ResetPreferences();
  const UiPreferences reset = fixture.Preferences();
  EXPECT_FALSE(reset.automatic_checks_answered);
  EXPECT_EQ(reset.check_interval_seconds, 0);
  EXPECT_EQ(reset.last_check_time, 0);
  EXPECT_EQ(reset.consecutive_check_failures, 0);
  EXPECT_EQ(reset.next_retry_time, 0);
  EXPECT_EQ(reset.snooze_until, 0);
  EXPECT_TRUE(reset.snoozed_version.empty());
  EXPECT_EQ(fixture.runner->GetUpdateCheckInterval(),
            dazzle_updater::kDefaultUpdateCheckIntervalSeconds);
  EXPECT_EQ(fixture.runner->GetLastUpdateCheckTime(), 0);
  EXPECT_EQ(fixture.runner->GetSnoozeUntil(), 0);
}

DAZZLE_TEST(updater_ui_scheduled_check_prompts_first_run_and_respects_refusal) {
  // First run: unanswered is due immediately so CheckForUpdatesIfDue shows permission prompt.
  {
    Fixture fixture;
    fixture.port.has_update = false;
    EXPECT_TRUE(fixture.runner->IsUpdateCheckDue());
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 0);
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    EXPECT_EQ(static_cast<int>(fixture.backend.LastState()),
              static_cast<int>(UiState::kPermission));
    EXPECT_EQ(fixture.port.checks.load(), 0);
    // While the permission window is visible, due is false and repeated calls do nothing.
    EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
    EXPECT_TRUE(fixture.runner->GetNextUpdateCheckDelaySeconds() > 0);
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    EXPECT_EQ(fixture.port.checks.load(), 0);

    // Accepting runs the initial check and records last_check_time.
    fixture.backend.Send(UiEventKind::kPrimary);
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.port.checks.load(), 1);
    EXPECT_EQ(fixture.runner->GetLastUpdateCheckTime(), fixture.clock.WallNowSeconds());
    EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(),
              dazzle_updater::kDefaultUpdateCheckIntervalSeconds);
  }

  // Refusing automatic checks sends NO background request, while manual check still works.
  {
    Fixture fixture;
    fixture.port.has_update = false;
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    fixture.backend.Send(UiEventKind::kSecondary);  // Don't Check
    fixture.runner->WaitForIdle();

    EXPECT_EQ(fixture.port.checks.load(), 0);
    EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), -1);

    fixture.clock.Advance(dazzle_updater::kDefaultUpdateCheckIntervalSeconds * 10);
    EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), -1);
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    EXPECT_TRUE(fixture.runner->CheckForUpdatesInBackground());
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.port.checks.load(), 0);

    // Manual CheckForUpdates() still works and records last successful check time.
    EXPECT_TRUE(fixture.runner->CheckForUpdates());
    EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kUpToDate));
    EXPECT_EQ(fixture.port.checks.load(), 1);
    EXPECT_EQ(fixture.runner->GetLastUpdateCheckTime(), fixture.clock.WallNowSeconds());
  }
}

DAZZLE_TEST(updater_ui_scheduled_check_interval_and_rapid_wakeups_do_not_duplicate) {
  Fixture fixture;
  fixture.store.Write(Answered());
  fixture.runner->SetUpdateCheckInterval(3600);
  fixture.port.has_update = false;
  fixture.port.GateChecks();

  EXPECT_TRUE(fixture.runner->IsUpdateCheckDue());
  EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 0);

  // Rapid repeated wakeups while check #1 is in flight produce only ONE request.
  EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
  EXPECT_TRUE(fixture.port.AwaitCheckStarted());
  EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
  EXPECT_TRUE(fixture.runner->GetNextUpdateCheckDelaySeconds() > 0);
  for (int i = 0; i < 5; ++i) {
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
  }
  fixture.port.Release();
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.port.checks.load(), 1);

  // Rapid repeated wakeups immediately after completion also do not duplicate.
  for (int i = 0; i < 5; ++i) {
    EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 3600);
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
  }
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.port.checks.load(), 1);

  // Just before due: still not due.
  fixture.clock.Advance(3599);
  EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
  EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 1);
  EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.port.checks.load(), 1);

  // Exactly due: runs check #2.
  fixture.clock.Advance(1);
  EXPECT_TRUE(fixture.runner->IsUpdateCheckDue());
  EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 0);
  EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.port.checks.load(), 2);
  EXPECT_EQ(fixture.runner->GetLastUpdateCheckTime(), fixture.clock.WallNowSeconds());
  EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 3600);
}

DAZZLE_TEST(updater_ui_failure_backoff_is_exponential_jittered_bounded_and_resets_on_success) {
  Fixture fixture;
  fixture.store.Write(Answered());
  fixture.port.check_ok = false;

  // Expected base backoff sequence (seconds): 300, 600, 1200, 2400, 4800, 9600, 19200, 38400, 76800, 86400, 86400
  const int64_t expected_bases[] = {
      300, 600, 1200, 2400, 4800, 9600, 19200, 38400, 76800, 86400, 86400};
  int64_t prev_delay = 0;

  for (size_t i = 0; i < sizeof(expected_bases) / sizeof(expected_bases[0]); ++i) {
    EXPECT_TRUE(fixture.runner->IsUpdateCheckDue());
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.port.checks.load(), static_cast<int>(i + 1));
    EXPECT_EQ(fixture.Preferences().consecutive_check_failures, static_cast<int32_t>(i + 1));

    const int64_t delay = fixture.runner->GetNextUpdateCheckDelaySeconds();
    const int64_t base = expected_bases[i];
    const int64_t min_delay = base - base / 5;
    const int64_t max_delay = base + base / 5;
    EXPECT_TRUE(delay >= min_delay);
    EXPECT_TRUE(delay <= max_delay);
    if (i > 0 && expected_bases[i] > expected_bases[i - 1]) {
      EXPECT_TRUE(delay > prev_delay);
    }
    prev_delay = delay;

    // Not due 1 second before retry deadline.
    fixture.clock.Advance(delay - 1);
    EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.port.checks.load(), static_cast<int>(i + 1));

    // Advance the final second so the next iteration is due.
    fixture.clock.Advance(1);
    EXPECT_TRUE(fixture.runner->IsUpdateCheckDue());
  }

  // Verify deterministic jitter varies across distinct wall timestamps / app names within bounds.
  std::vector<int64_t> samples;
  for (int i = 0; i < 6; ++i) {
    Fixture probe;
    probe.store.Write(Answered());
    probe.clock.SetWall(1700000000 + i * 137);
    probe.port.check_ok = false;
    probe.runner->CheckForUpdatesIfDue();
    probe.runner->WaitForIdle();
    const int64_t d = probe.runner->GetNextUpdateCheckDelaySeconds();
    EXPECT_TRUE(d >= 240 && d <= 360);
    samples.push_back(d);
  }
  bool saw_variation = false;
  for (size_t i = 1; i < samples.size(); ++i) {
    if (samples[i] != samples[0]) {
      saw_variation = true;
      break;
    }
  }
  EXPECT_TRUE(saw_variation);

  // Manual check succeeding clears failure backoff and updates last_check_time.
  fixture.port.check_ok = true;
  fixture.port.has_update = false;
  EXPECT_TRUE(fixture.runner->CheckForUpdates());
  EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kUpToDate));
  fixture.backend.Send(UiEventKind::kPrimary);  // OK -> close
  EXPECT_EQ(fixture.Preferences().consecutive_check_failures, 0);
  EXPECT_EQ(fixture.Preferences().next_retry_time, 0);
  EXPECT_EQ(fixture.runner->GetLastUpdateCheckTime(), fixture.clock.WallNowSeconds());
  EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(),
            dazzle_updater::kDefaultUpdateCheckIntervalSeconds);
}

DAZZLE_TEST(updater_ui_snooze_later_expiry_newer_version_skip_and_manual_override) {
  // 1. Clicking Later on Available sets snooze; same version suppressed until expiry;
  //    a newer version supersedes snooze immediately.
  {
    Fixture fixture;
    fixture.store.Write(Answered());
    fixture.runner->SetUpdateCheckInterval(3600);
    fixture.port.version = "1.2.3";
    fixture.port.display_version = "1.2.3";

    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));

    fixture.backend.Send(UiEventKind::kSecondary);  // Later
    EXPECT_FALSE(fixture.runner->IsVisible());
    EXPECT_EQ(fixture.Preferences().snoozed_version, "1.2.3");
    EXPECT_EQ(fixture.runner->GetSnoozeUntil(), fixture.clock.WallNowSeconds() + 3600);
    EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 3600);

    // Explicit background check during snooze for the SAME version stays silent.
    fixture.clock.Advance(1000);
    const int draws_before = fixture.backend.Draws();
    EXPECT_TRUE(fixture.runner->CheckForUpdatesInBackground());
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.backend.Draws(), draws_before);
    EXPECT_FALSE(fixture.runner->IsVisible());

    // Newer version (1.2.4) supersedes snooze immediately on background check!
    fixture.port.version = "1.2.4";
    fixture.port.display_version = "1.2.4";
    EXPECT_TRUE(fixture.runner->CheckForUpdatesInBackground());
    EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));
    EXPECT_EQ(fixture.runner->GetSnoozeUntil(), 0);
    EXPECT_TRUE(fixture.Preferences().snoozed_version.empty());

    // Clicking Skip clears snooze and permanently skips 1.2.4 across intervals.
    fixture.backend.Send(UiEventKind::kSkip);
    EXPECT_EQ(fixture.Preferences().skipped_version, "1.2.4");
    EXPECT_EQ(fixture.Preferences().snooze_until, 0);
    EXPECT_TRUE(fixture.Preferences().snoozed_version.empty());

    fixture.clock.Advance(3600);
    EXPECT_TRUE(fixture.runner->IsUpdateCheckDue());
    const int draws_after_skip = fixture.backend.Draws();
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.backend.Draws(), draws_after_skip);  // still skipped

    // Newer version 1.2.5 supersedes skip as well.
    fixture.clock.Advance(3600);
    fixture.port.version = "1.2.5";
    fixture.port.display_version = "1.2.5";
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));
    EXPECT_TRUE(fixture.Preferences().skipped_version.empty());
  }

  // 2. Snooze expiry re-prompts the same version; explicit API SnoozeUpdateReminder works;
  //    manual CheckForUpdates clears snooze.
  {
    Fixture fixture;
    fixture.store.Write(Answered());
    fixture.runner->SetUpdateCheckInterval(3600);
    fixture.port.version = "2.0.0";
    fixture.port.display_version = "2.0.0";

    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));
    fixture.backend.Send(UiEventKind::kSecondary);  // Later -> snooze 3600s
    EXPECT_EQ(fixture.runner->GetSnoozeUntil(), fixture.clock.WallNowSeconds() + 3600);

    // Advance past snooze expiry -> due again -> prompts 2.0.0 again!
    fixture.clock.Advance(3600);
    EXPECT_EQ(fixture.runner->GetSnoozeUntil(), 0);
    EXPECT_TRUE(fixture.runner->IsUpdateCheckDue());
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));
    fixture.backend.Send(UiEventKind::kSecondary);

    // Explicit API SnoozeUpdateReminder extends snooze beyond check interval.
    fixture.runner->SnoozeUpdateReminder(7200);
    EXPECT_EQ(fixture.runner->GetSnoozeUntil(), fixture.clock.WallNowSeconds() + 7200);
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 7200);
    fixture.runner->SnoozeUpdateReminder(-5);  // invalid negative ignored
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 7200);

    // Manual CheckForUpdates clears snooze immediately.
    EXPECT_TRUE(fixture.runner->CheckForUpdates());
    EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));
    EXPECT_EQ(fixture.runner->GetSnoozeUntil(), 0);
    EXPECT_TRUE(fixture.Preferences().snoozed_version.empty());
    fixture.backend.Send(UiEventKind::kSecondary);

    // SnoozeUpdateReminder(0) clears snooze.
    EXPECT_TRUE(fixture.runner->GetSnoozeUntil() > 0);
    fixture.runner->SnoozeUpdateReminder(0);
    EXPECT_EQ(fixture.runner->GetSnoozeUntil(), 0);
    EXPECT_TRUE(fixture.Preferences().snoozed_version.empty());
  }

  // 3. Clicking Later on Downloaded also persists snooze while keeping package for manual check.
  {
    Fixture fixture;
    fixture.store.Write(Answered(/*automatic_downloads=*/true));
    fixture.runner->SetUpdateCheckInterval(3600);
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kDownloaded));

    fixture.backend.Send(UiEventKind::kSecondary);  // Later
    EXPECT_EQ(fixture.Preferences().snoozed_version, "1.2.3");
    EXPECT_EQ(fixture.runner->GetSnoozeUntil(), fixture.clock.WallNowSeconds() + 3600);

    // Manual check clears snooze and re-shows Downloaded without re-checking.
    const int checks = fixture.port.checks.load();
    EXPECT_TRUE(fixture.runner->CheckForUpdates());
    EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kDownloaded));
    EXPECT_EQ(fixture.port.checks.load(), checks);
    EXPECT_EQ(fixture.runner->GetSnoozeUntil(), 0);
  }
}

DAZZLE_TEST(updater_ui_sleep_resume_fires_once_without_burst) {
  Fixture fixture;
  fixture.store.Write(Answered());
  fixture.runner->SetUpdateCheckInterval(3600);
  fixture.port.has_update = false;

  EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.port.checks.load(), 1);
  EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 3600);

  // Simulate 3-day system sleep where wall clock jumps +3 days but monotonic clock pauses
  // (advances only 2 seconds).
  fixture.clock.AdvanceWallOnly(3 * 86400);
  fixture.clock.AdvanceMonotonicOnly(2);

  EXPECT_TRUE(fixture.runner->IsUpdateCheckDue());
  EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 0);

  // Multiple wake notifications fire only ONE check (no catch-up burst).
  EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
  EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
  fixture.runner->WaitForIdle();
  EXPECT_EQ(fixture.port.checks.load(), 2);
  EXPECT_EQ(fixture.runner->GetLastUpdateCheckTime(), fixture.clock.WallNowSeconds());
  EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
  EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 3600);
}

DAZZLE_TEST(updater_ui_clock_rollback_same_process_never_stalls_or_duplicates) {
  // 1. Rollback during normal check interval (small and huge backwards jumps).
  {
    Fixture fixture;
    fixture.store.Write(Answered());
    fixture.runner->SetUpdateCheckInterval(3600);
    fixture.port.has_update = false;

    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.port.checks.load(), 1);
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 3600);

    // 100s pass monotonically, while wall clock jumps backwards by 10 years!
    fixture.clock.AdvanceMonotonicOnly(100);
    fixture.clock.AdvanceWallOnly(-10 * 365 * 86400);

    // Must NOT fire a duplicate check AND must NOT push next check 10 years into the future.
    EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 3500);
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.port.checks.load(), 1);

    // Remaining 3500s elapse -> due on time.
    fixture.clock.Advance(3500);
    EXPECT_TRUE(fixture.runner->IsUpdateCheckDue());
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.port.checks.load(), 2);
  }

  // 2. Rollback during failure backoff and snooze preserves remaining monotonic delay.
  {
    Fixture fixture;
    fixture.store.Write(Answered());
    fixture.port.check_ok = false;

    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    fixture.runner->WaitForIdle();
    const int64_t initial_backoff = fixture.runner->GetNextUpdateCheckDelaySeconds();
    EXPECT_TRUE(initial_backoff >= 240 && initial_backoff <= 360);

    fixture.clock.AdvanceMonotonicOnly(50);
    fixture.clock.AdvanceWallOnly(-86400 * 30);

    EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), initial_backoff - 50);
    EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
    fixture.runner->WaitForIdle();
    EXPECT_EQ(fixture.port.checks.load(), 1);

    // Snooze rollback.
    fixture.runner->SnoozeUpdateReminder(7200);
    fixture.clock.AdvanceMonotonicOnly(200);
    fixture.clock.AdvanceWallOnly(-86400 * 100);
    EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), 7000);
    EXPECT_EQ(fixture.runner->GetSnoozeUntil(), fixture.clock.WallNowSeconds() + 7000);
  }
}

DAZZLE_TEST(updater_ui_clock_rollback_across_restarts_never_stalls_or_duplicates) {
  MemoryStore shared_store;
  dazzle_updater::internal::UiStrings strings = dazzle_updater::internal::UiStringsFor({"en"});

  // Process 1 runs with a misconfigured clock 5 years in the future, succeeds and clicks Later.
  {
    RecordingBackend backend;
    ScriptedPort port;
    FakeClock future_clock(1900000000, 100);
    UiRunner runner(backend, port, shared_store, strings, future_clock);
    runner.SetAppName("Test App");
    runner.SetAutomaticChecksEnabled(true);
    runner.SetUpdateCheckInterval(3600);
    EXPECT_TRUE(runner.CheckForUpdatesIfDue());
    runner.WaitForIdle();
    EXPECT_EQ(static_cast<int>(backend.LastState()), static_cast<int>(UiState::kAvailable));
    backend.Send(UiEventKind::kSecondary);  // Later -> snooze +3600s in future frame
  }

  // Process 2 starts after NTP rolled wall clock back 5 years.
  {
    RecordingBackend backend;
    ScriptedPort port;
    FakeClock corrected_clock(1700000000, 10);
    UiRunner runner(backend, port, shared_store, strings, corrected_clock);
    runner.SetAppName("Test App");

    // Must NOT stall for 5 years and must NOT fire a duplicate check immediately.
    EXPECT_FALSE(runner.IsUpdateCheckDue());
    const int64_t delay = runner.GetNextUpdateCheckDelaySeconds();
    EXPECT_EQ(delay, 3600);
    EXPECT_TRUE(runner.CheckForUpdatesIfDue());
    runner.WaitForIdle();
    EXPECT_EQ(port.checks.load(), 0);
    EXPECT_EQ(shared_store.Read().last_check_time, 1700000000);
    EXPECT_EQ(shared_store.Read().snooze_until, 1700003600);

    // After one interval, check runs normally.
    corrected_clock.Advance(3600);
    EXPECT_TRUE(runner.IsUpdateCheckDue());
    EXPECT_TRUE(runner.CheckForUpdatesIfDue());
    runner.WaitForIdle();
    EXPECT_EQ(port.checks.load(), 1);
  }

  // Process 3: persisted failure backoff with no last_check_time + 5-year rollback is bounded.
  {
    UiPreferences prefs = Answered();
    prefs.consecutive_check_failures = 2;
    prefs.next_retry_time = 1900000600;
    shared_store.Write(prefs);

    RecordingBackend backend;
    ScriptedPort port;
    FakeClock corrected_clock(1700000000, 10);
    UiRunner runner(backend, port, shared_store, strings, corrected_clock);
    runner.SetAppName("Test App");

    EXPECT_FALSE(runner.IsUpdateCheckDue());
    const int64_t delay = runner.GetNextUpdateCheckDelaySeconds();
    EXPECT_TRUE(delay > 0 && delay <= 720);  // bounded to failure-2 upper bound (600 + 20%)
    EXPECT_TRUE(runner.CheckForUpdatesIfDue());
    runner.WaitForIdle();
    EXPECT_EQ(port.checks.load(), 0);
  }
}

DAZZLE_TEST(updater_ui_manual_check_adopts_scheduled_check_and_updates_schedule) {
  Fixture fixture;
  fixture.store.Write(Answered());
  fixture.runner->SetUpdateCheckInterval(3600);
  fixture.port.GateChecks();

  // Scheduled check starts in background.
  EXPECT_TRUE(fixture.runner->CheckForUpdatesIfDue());
  EXPECT_TRUE(fixture.port.AwaitCheckStarted());
  EXPECT_EQ(fixture.backend.Draws(), 0);

  // Manual check adopts it and shows Checking.
  EXPECT_TRUE(fixture.runner->CheckForUpdates());
  EXPECT_EQ(static_cast<int>(fixture.backend.LastState()), static_cast<int>(UiState::kChecking));
  EXPECT_EQ(fixture.port.checks.load(), 1);

  fixture.port.Release();
  EXPECT_EQ(static_cast<int>(fixture.Settle().state), static_cast<int>(UiState::kAvailable));
  EXPECT_EQ(fixture.port.checks.load(), 1);
  EXPECT_EQ(fixture.runner->GetLastUpdateCheckTime(), fixture.clock.WallNowSeconds());
  EXPECT_EQ(fixture.Preferences().consecutive_check_failures, 0);
  EXPECT_EQ(fixture.Preferences().next_retry_time, 0);
}

DAZZLE_TEST(updater_ui_scheduled_api_when_backend_unavailable) {
  Fixture fixture;
  fixture.backend.available = false;
  EXPECT_FALSE(fixture.runner->CheckForUpdatesIfDue());
  EXPECT_FALSE(fixture.runner->IsUpdateCheckDue());
  EXPECT_EQ(fixture.runner->GetNextUpdateCheckDelaySeconds(), -1);
  EXPECT_EQ(fixture.port.checks.load(), 0);
}
