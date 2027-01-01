// Cross-process helper for updater_ui_preferences_windows_test.cpp.
// When copied to distinct temporary executable names (with no VERSIONINFO ProductName),
// each copy resolves to its own HKCU\Software\<ExeName>\dazzle_updater key through the
// real production GetUiPreferencesStore() and UpdaterUI::GetInstance() paths.

#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "../src/foundation/updater_ui_preferences.h"
#include "../src/updater_ui.h"
#include "../src/updater_ui_strings.h"

namespace {

std::wstring Widen(const std::string& value) {
  if (value.empty()) {
    return std::wstring();
  }
  const int length = MultiByteToWideChar(CP_UTF8, 0, value.data(),
                                         static_cast<int>(value.size()), nullptr, 0);
  if (length <= 0) {
    return std::wstring();
  }
  std::wstring wide(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), wide.data(),
                      length);
  return wide;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    return 2;
  }
  const std::string command = argv[1];
  if (command == "read") {
    const dazzle_updater::UiPreferences prefs = dazzle_updater::GetUiPreferencesStore().Read();
    auto& ui = dazzle_updater::UpdaterUI::GetInstance();
    std::printf(
        "answered=%d\nchecks=%d\ndownloads=%d\nskipped=%s\ninterval=%lld\nui_interval=%lld\n"
        "ui_checks=%d\nui_downloads=%d\n",
        prefs.automatic_checks_answered ? 1 : 0, prefs.automatic_checks ? 1 : 0,
        prefs.automatic_downloads ? 1 : 0, prefs.skipped_version.c_str(),
        static_cast<long long>(prefs.check_interval_seconds),
        static_cast<long long>(ui.GetUpdateCheckInterval()),
        ui.IsAutomaticChecksEnabled() ? 1 : 0, ui.IsAutomaticDownloadsEnabled() ? 1 : 0);
    return 0;
  }
  if (command == "refuse") {
    dazzle_updater::UpdaterUI::GetInstance().SetAutomaticChecksEnabled(false);
    return 0;
  }
  if (command == "set" && argc >= 4) {
    const bool checks = std::string(argv[2]) == "1";
    const bool downloads = std::string(argv[3]) == "1";
    const std::string skipped = argc >= 5 ? std::string(argv[4]) : std::string();
    auto& ui = dazzle_updater::UpdaterUI::GetInstance();
    ui.SetAutomaticChecksEnabled(checks);
    ui.SetAutomaticDownloadsEnabled(downloads);
    ui.SetUpdateCheckInterval(7200);
    dazzle_updater::UiPreferences prefs = dazzle_updater::GetUiPreferencesStore().Read();
    prefs.skipped_version = skipped;
    dazzle_updater::GetUiPreferencesStore().Write(prefs);
    return 0;
  }
  if (command == "reset") {
    dazzle_updater::UpdaterUI::GetInstance().ResetPreferences();
    return 0;
  }
  if (command == "lang") {
    if (argc >= 3) {
      std::wstring multi_sz;
      for (int i = 2; i < argc; ++i) {
        multi_sz += Widen(argv[i]);
        multi_sz.push_back(L'\0');
      }
      multi_sz.push_back(L'\0');
      ULONG count = 0;
      if (!SetProcessPreferredUILanguages(MUI_LANGUAGE_NAME, multi_sz.c_str(), &count)) {
        std::printf("unsupported_set=%lu\n", static_cast<unsigned long>(GetLastError()));
        return 3;
      }
    }
    const std::vector<std::string> langs = dazzle_updater::UiPreferredLanguages();
    const dazzle_updater::internal::UiStrings& strings = dazzle_updater::internal::GetUiStrings();
    std::printf("first_lang=%s\nsoftware_update=%s\n",
                langs.empty() ? "" : langs[0].c_str(), strings.software_update);
    return 0;
  }
  return 2;
}
