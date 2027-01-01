#include "updater_ui.h"

#include "foundation/updater_ui_backend.h"
#include "updater_ui_port.h"
#include "updater_ui_runner.h"
#include "updater_ui_strings.h"

// The public class is a facade: it owns nothing, and forwards to the one state machine,
// which owns the module's worker thread and its memory. The state machine is not
// destroyed — an application quits through its own platform (see the note below) — so
// making it a leaked singleton is deliberate rather than a leak.

namespace dazzle_updater {
namespace {

internal::UiRunner& Runner() {
  static internal::UiRunner* runner = [] {
    auto* instance = new internal::UiRunner(internal::GetUiBackend(), internal::GetUpdaterPort(),
                                            GetUiPreferencesStore(), internal::GetUiStrings());
#ifdef DAZZLE_STORE_ONLY
    instance->SetAutomaticDownloadsAllowed(false);
#endif
    return instance;
  }();
  return *runner;
}

}  // namespace

internal::UiRunner& internal::GetUiRunner() { return Runner(); }

UpdaterUI::UpdaterUI() = default;
UpdaterUI::~UpdaterUI() = default;

UpdaterUI& UpdaterUI::GetInstance() {
  static UpdaterUI instance;
  return instance;
}

bool UpdaterUI::CheckForUpdates() { return Runner().CheckForUpdates(); }

bool UpdaterUI::CheckForUpdatesInBackground() { return Runner().CheckForUpdatesInBackground(); }

bool UpdaterUI::CheckForUpdatesIfDue() { return Runner().CheckForUpdatesIfDue(); }

bool UpdaterUI::IsUpdateCheckDue() const { return Runner().IsUpdateCheckDue(); }

int64_t UpdaterUI::GetNextUpdateCheckDelaySeconds() const {
  return Runner().GetNextUpdateCheckDelaySeconds();
}

int64_t UpdaterUI::GetLastUpdateCheckTime() const { return Runner().GetLastUpdateCheckTime(); }

void UpdaterUI::SetUpdateCheckInterval(int64_t seconds) {
  Runner().SetUpdateCheckInterval(seconds);
}

int64_t UpdaterUI::GetUpdateCheckInterval() const { return Runner().GetUpdateCheckInterval(); }

void UpdaterUI::SnoozeUpdateReminder(int64_t seconds) { Runner().SnoozeUpdateReminder(seconds); }

int64_t UpdaterUI::GetSnoozeUntil() const { return Runner().GetSnoozeUntil(); }

bool UpdaterUI::IsVisible() const { return Runner().IsVisible(); }

void UpdaterUI::SetAppName(const std::string& name) { Runner().SetAppName(name); }

std::string UpdaterUI::GetAppName() const { return Runner().GetAppName(); }

void UpdaterUI::SetAccentColor(const std::string& color) { Runner().SetAccentColor(color); }

std::string UpdaterUI::GetAccentColor() const { return Runner().GetAccentColor(); }

void UpdaterUI::SetAppearance(const std::string& appearance) {
  Runner().SetAppearance(appearance);
}

std::string UpdaterUI::GetAppearance() const { return Runner().GetAppearance(); }

void UpdaterUI::SetBackgroundColor(const std::string& color) {
  Runner().SetBackgroundColor(color);
}

std::string UpdaterUI::GetBackgroundColor() const { return Runner().GetBackgroundColor(); }

void UpdaterUI::SetAutomaticChecksEnabled(bool enabled) {
  Runner().SetAutomaticChecksEnabled(enabled);
}

bool UpdaterUI::IsAutomaticChecksEnabled() const { return Runner().IsAutomaticChecksEnabled(); }

void UpdaterUI::SetAutomaticDownloadsEnabled(bool enabled) {
  Runner().SetAutomaticDownloadsEnabled(enabled);
}

void UpdaterUI::ResetPreferences() { Runner().ResetPreferences(); }

bool UpdaterUI::IsAutomaticDownloadsEnabled() const { return Runner().IsAutomaticDownloadsEnabled(); }

void UpdaterUI::SetAutomaticDownloadsAllowed(bool allowed) {
#ifndef DAZZLE_STORE_ONLY
  Runner().SetAutomaticDownloadsAllowed(allowed);
#endif
}

bool UpdaterUI::IsAutomaticDownloadsAllowed() const { return Runner().IsAutomaticDownloadsAllowed(); }

}  // namespace dazzle_updater
