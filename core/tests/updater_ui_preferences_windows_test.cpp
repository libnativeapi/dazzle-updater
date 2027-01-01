#include "test_support.h"

#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "../src/foundation/updater_ui_preferences.h"
#include "../src/platform/windows/updater_ui_preferences_windows.h"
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

class ScopedRegistryKeyTree {
 public:
  explicit ScopedRegistryKeyTree(std::wstring root_subkey)
      : root_subkey_(std::move(root_subkey)) {
    RegDeleteTreeW(HKEY_CURRENT_USER, root_subkey_.c_str());
  }

  ~ScopedRegistryKeyTree() {
    RegDeleteTreeW(HKEY_CURRENT_USER, root_subkey_.c_str());
  }

  const std::wstring& root() const { return root_subkey_; }

 private:
  std::wstring root_subkey_;
};

class ScopedTempDirectory {
 public:
  explicit ScopedTempDirectory(std::filesystem::path path) : path_(std::move(path)) {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
    std::filesystem::create_directories(path_, ec);
  }

  ~ScopedTempDirectory() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

class ScopedThreadPreferredLanguages {
 public:
  ScopedThreadPreferredLanguages() = default;
  ~ScopedThreadPreferredLanguages() {
    SetThreadPreferredUILanguages(MUI_LANGUAGE_NAME, nullptr, nullptr);
  }

  bool Set(const std::vector<std::wstring>& tags) {
    std::wstring multi_sz;
    for (const std::wstring& tag : tags) {
      multi_sz += tag;
      multi_sz.push_back(L'\0');
    }
    multi_sz.push_back(L'\0');
    ULONG count = 0;
    return SetThreadPreferredUILanguages(MUI_LANGUAGE_NAME, multi_sz.c_str(), &count) != FALSE;
  }

  void Clear() { SetThreadPreferredUILanguages(MUI_LANGUAGE_NAME, nullptr, nullptr); }
};

struct ProcessOutput {
  DWORD exit_code = 1;
  std::string stdout_text;
};

ProcessOutput RunHelper(const std::filesystem::path& exe_path,
                        const std::vector<std::wstring>& args) {
  ProcessOutput result;
  SECURITY_ATTRIBUTES security = {};
  security.nLength = sizeof(security);
  security.bInheritHandle = TRUE;

  HANDLE read_pipe = nullptr;
  HANDLE write_pipe = nullptr;
  if (!CreatePipe(&read_pipe, &write_pipe, &security, 0)) {
    return result;
  }
  SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

  std::wstring command_line = L"\"" + exe_path.wstring() + L"\"";
  for (const std::wstring& arg : args) {
    command_line += L" \"" + arg + L"\"";
  }
  std::vector<wchar_t> mutable_cmd(command_line.begin(), command_line.end());
  mutable_cmd.push_back(L'\0');

  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdOutput = write_pipe;
  startup.hStdError = write_pipe;
  startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

  PROCESS_INFORMATION process = {};
  const BOOL created = CreateProcessW(exe_path.c_str(), mutable_cmd.data(), nullptr, nullptr, TRUE,
                                      CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  CloseHandle(write_pipe);
  if (!created) {
    CloseHandle(read_pipe);
    return result;
  }

  char buffer[512];
  DWORD bytes_read = 0;
  while (ReadFile(read_pipe, buffer, sizeof(buffer), &bytes_read, nullptr) && bytes_read > 0) {
    result.stdout_text.append(buffer, bytes_read);
  }
  CloseHandle(read_pipe);

  WaitForSingleObject(process.hProcess, 15000);
  GetExitCodeProcess(process.hProcess, &result.exit_code);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return result;
}

std::map<std::string, std::string> ParseKeyValues(const std::string& text) {
  std::map<std::string, std::string> values;
  std::istringstream stream(text);
  std::string line;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    const size_t eq = line.find('=');
    if (eq != std::string::npos) {
      values[line.substr(0, eq)] = line.substr(eq + 1);
    }
  }
  return values;
}

}  // namespace

DAZZLE_TEST(windows_preferences_subkey_isolation_and_sanitization) {
  EXPECT_EQ(dazzle_updater::internal::BuildWindowsPreferencesSubkey("Acme", "MyApp"),
            std::wstring(L"Software\\Acme\\MyApp\\dazzle_updater"));
  EXPECT_EQ(dazzle_updater::internal::BuildWindowsPreferencesSubkey("", "MyApp"),
            std::wstring(L"Software\\MyApp\\dazzle_updater"));
  EXPECT_EQ(dazzle_updater::internal::BuildWindowsPreferencesSubkey("  ", ""),
            std::wstring(L"Software\\updater-ui\\dazzle_updater"));
  EXPECT_EQ(dazzle_updater::internal::BuildWindowsPreferencesSubkey("A\\B", "C/D"),
            std::wstring(L"Software\\A_B\\C_D\\dazzle_updater"));
  EXPECT_EQ(dazzle_updater::internal::BuildWindowsPreferencesSubkey("..", "."),
            std::wstring(L"Software\\__\\_\\dazzle_updater"));
}

DAZZLE_TEST(windows_preferences_unanswered_vs_refused_and_round_trip) {
  const std::string company =
      "DazzleUpdaterTest_" + std::to_string(GetCurrentProcessId()) + "_RoundTrip";
  ScopedRegistryKeyTree cleanup(L"Software\\" + Widen(company));

  const std::wstring app_a_key =
      dazzle_updater::internal::BuildWindowsPreferencesSubkey(company, "AppA");
  const std::wstring app_b_key =
      dazzle_updater::internal::BuildWindowsPreferencesSubkey(company, "AppB");

  // Fresh key: unanswered.
  {
    auto store = dazzle_updater::internal::CreateWindowsRegistryPreferencesStore(app_a_key);
    const auto prefs = store->Read();
    EXPECT_FALSE(prefs.automatic_checks_answered);
    EXPECT_FALSE(prefs.automatic_checks);
    EXPECT_FALSE(prefs.automatic_downloads);
    EXPECT_TRUE(prefs.skipped_version.empty());
  }

  // Explicit refusal (answered=true, checks=false) must be distinct from unanswered.
  {
    auto store = dazzle_updater::internal::CreateWindowsRegistryPreferencesStore(app_a_key);
    dazzle_updater::UiPreferences refused;
    refused.automatic_checks_answered = true;
    refused.automatic_checks = false;
    store->Write(refused);
  }
  {
    auto fresh_store = dazzle_updater::internal::CreateWindowsRegistryPreferencesStore(app_a_key);
    const auto prefs = fresh_store->Read();
    EXPECT_TRUE(prefs.automatic_checks_answered);
    EXPECT_FALSE(prefs.automatic_checks);
    EXPECT_FALSE(prefs.automatic_downloads);
    EXPECT_TRUE(prefs.skipped_version.empty());
  }

  // Write all preferences for AppA and an unrelated host value in the same registry key.
  {
    auto store_a = dazzle_updater::internal::CreateWindowsRegistryPreferencesStore(app_a_key);
    dazzle_updater::UiPreferences enabled;
    enabled.automatic_checks_answered = true;
    enabled.automatic_checks = true;
    enabled.automatic_downloads = true;
    enabled.skipped_version = "2.1.0-beta.3";
    enabled.check_interval_seconds = 7200;
    enabled.last_check_time = 1700001234;
    enabled.consecutive_check_failures = 4;
    enabled.next_retry_time = 1700003634;
    enabled.snooze_until = 1700008434;
    enabled.snoozed_version = "2.2.0";
    store_a->Write(enabled);

    HKEY key = nullptr;
    EXPECT_EQ(RegOpenKeyExW(HKEY_CURRENT_USER, app_a_key.c_str(), 0, KEY_SET_VALUE, &key),
              ERROR_SUCCESS);
    const wchar_t* host_value = L"keep-me";
    EXPECT_EQ(RegSetValueExW(key, L"HostOwnValue", 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(host_value),
                             static_cast<DWORD>((wcslen(host_value) + 1) * sizeof(wchar_t))),
              ERROR_SUCCESS);
    RegCloseKey(key);
  }

  // AppB stays isolated and stores its own preferences independently.
  {
    auto store_b = dazzle_updater::internal::CreateWindowsRegistryPreferencesStore(app_b_key);
    const auto initial_b = store_b->Read();
    EXPECT_FALSE(initial_b.automatic_checks_answered);

    dazzle_updater::UiPreferences prefs_b;
    prefs_b.automatic_checks_answered = true;
    prefs_b.automatic_checks = true;
    prefs_b.automatic_downloads = false;
    prefs_b.skipped_version = "9.0.0";
    store_b->Write(prefs_b);
  }

  // Read AppA back through a fresh store instance.
  {
    auto fresh_a = dazzle_updater::internal::CreateWindowsRegistryPreferencesStore(app_a_key);
    const auto prefs = fresh_a->Read();
    EXPECT_TRUE(prefs.automatic_checks_answered);
    EXPECT_TRUE(prefs.automatic_checks);
    EXPECT_TRUE(prefs.automatic_downloads);
    EXPECT_EQ(prefs.skipped_version, std::string("2.1.0-beta.3"));
    EXPECT_EQ(prefs.check_interval_seconds, 7200);
    EXPECT_EQ(prefs.last_check_time, 1700001234);
    EXPECT_EQ(prefs.consecutive_check_failures, 4);
    EXPECT_EQ(prefs.next_retry_time, 1700003634);
    EXPECT_EQ(prefs.snooze_until, 1700008434);
    EXPECT_EQ(prefs.snoozed_version, std::string("2.2.0"));

    // Resetting AppA clears its values, preserves HostOwnValue, and leaves AppB intact.
    fresh_a->Write({});
    const auto after_reset = fresh_a->Read();
    EXPECT_FALSE(after_reset.automatic_checks_answered);
    EXPECT_FALSE(after_reset.automatic_checks);
    EXPECT_FALSE(after_reset.automatic_downloads);
    EXPECT_TRUE(after_reset.skipped_version.empty());
    EXPECT_EQ(after_reset.check_interval_seconds, 0);
    EXPECT_EQ(after_reset.last_check_time, 0);
    EXPECT_EQ(after_reset.consecutive_check_failures, 0);
    EXPECT_EQ(after_reset.next_retry_time, 0);
    EXPECT_EQ(after_reset.snooze_until, 0);
    EXPECT_TRUE(after_reset.snoozed_version.empty());

    HKEY key = nullptr;
    EXPECT_EQ(RegOpenKeyExW(HKEY_CURRENT_USER, app_a_key.c_str(), 0, KEY_READ, &key),
              ERROR_SUCCESS);
    DWORD type = 0;
    wchar_t buf[32] = {};
    DWORD size = sizeof(buf);
    EXPECT_EQ(RegQueryValueExW(key, L"HostOwnValue", nullptr, &type,
                               reinterpret_cast<LPBYTE>(buf), &size),
              ERROR_SUCCESS);
    EXPECT_EQ(std::wstring(buf), std::wstring(L"keep-me"));
    RegCloseKey(key);
  }

  {
    auto fresh_b = dazzle_updater::internal::CreateWindowsRegistryPreferencesStore(app_b_key);
    const auto prefs_b = fresh_b->Read();
    EXPECT_TRUE(prefs_b.automatic_checks_answered);
    EXPECT_TRUE(prefs_b.automatic_checks);
    EXPECT_FALSE(prefs_b.automatic_downloads);
    EXPECT_EQ(prefs_b.skipped_version, std::string("9.0.0"));
  }
}

DAZZLE_TEST(windows_preferences_cross_process_persistence_and_reset_isolation) {
  const std::filesystem::path helper_source = std::filesystem::path(DAZZLE_WIN_PREFS_HELPER_PATH);
  EXPECT_TRUE(std::filesystem::is_regular_file(helper_source));

  const std::string pid = std::to_string(GetCurrentProcessId());
  const std::string app_a_name = "DazzleTestAppA_" + pid;
  const std::string app_b_name = "DazzleTestAppB_" + pid;

  ScopedRegistryKeyTree cleanup_a(L"Software\\" + Widen(app_a_name));
  ScopedRegistryKeyTree cleanup_b(L"Software\\" + Widen(app_b_name));
  ScopedTempDirectory temp_dir(std::filesystem::temp_directory_path() /
                               ("dazzle-win-prefs-test-" + pid));

  const std::filesystem::path app_a_exe = temp_dir.path() / (app_a_name + ".exe");
  const std::filesystem::path app_b_exe = temp_dir.path() / (app_b_name + ".exe");
  std::error_code ec;
  std::filesystem::copy_file(helper_source, app_a_exe,
                             std::filesystem::copy_options::overwrite_existing, ec);
  EXPECT_FALSE(static_cast<bool>(ec));
  std::filesystem::copy_file(helper_source, app_b_exe,
                             std::filesystem::copy_options::overwrite_existing, ec);
  EXPECT_FALSE(static_cast<bool>(ec));

  // 1. AppA starts unanswered.
  {
    const auto out = RunHelper(app_a_exe, {L"read"});
    EXPECT_EQ(out.exit_code, static_cast<DWORD>(0));
    auto kv = ParseKeyValues(out.stdout_text);
    EXPECT_EQ(kv["answered"], std::string("0"));
    EXPECT_EQ(kv["checks"], std::string("0"));
    EXPECT_EQ(kv["downloads"], std::string("0"));
    EXPECT_EQ(kv["skipped"], std::string(""));
  }

  // 2. AppA explicitly refuses automatic checks, then restarts in a new process.
  {
    const auto set_out = RunHelper(app_a_exe, {L"refuse"});
    EXPECT_EQ(set_out.exit_code, static_cast<DWORD>(0));

    const auto read_out = RunHelper(app_a_exe, {L"read"});
    EXPECT_EQ(read_out.exit_code, static_cast<DWORD>(0));
    auto kv = ParseKeyValues(read_out.stdout_text);
    EXPECT_EQ(kv["answered"], std::string("1"));
    EXPECT_EQ(kv["checks"], std::string("0"));
    EXPECT_EQ(kv["ui_checks"], std::string("0"));
  }

  // 3. AppA enables checks + downloads and skips 2.5.0; AppB stays unanswered and sets its own.
  {
    EXPECT_EQ(RunHelper(app_a_exe, {L"set", L"1", L"1", L"2.5.0"}).exit_code,
              static_cast<DWORD>(0));

    const auto b_initial = RunHelper(app_b_exe, {L"read"});
    EXPECT_EQ(b_initial.exit_code, static_cast<DWORD>(0));
    auto kv_b0 = ParseKeyValues(b_initial.stdout_text);
    EXPECT_EQ(kv_b0["answered"], std::string("0"));

    EXPECT_EQ(RunHelper(app_b_exe, {L"set", L"1", L"0", L"9.0.0"}).exit_code,
              static_cast<DWORD>(0));
  }

  // 4. Restart AppA: restores choices, then ResetPreferences() clears only AppA.
  {
    const auto a_before = RunHelper(app_a_exe, {L"read"});
    EXPECT_EQ(a_before.exit_code, static_cast<DWORD>(0));
    auto kv = ParseKeyValues(a_before.stdout_text);
    EXPECT_EQ(kv["answered"], std::string("1"));
    EXPECT_EQ(kv["checks"], std::string("1"));
    EXPECT_EQ(kv["downloads"], std::string("1"));
    EXPECT_EQ(kv["skipped"], std::string("2.5.0"));
    EXPECT_EQ(kv["interval"], std::string("7200"));
    EXPECT_EQ(kv["ui_interval"], std::string("7200"));
    EXPECT_EQ(kv["ui_checks"], std::string("1"));
    EXPECT_EQ(kv["ui_downloads"], std::string("1"));

    EXPECT_EQ(RunHelper(app_a_exe, {L"reset"}).exit_code, static_cast<DWORD>(0));
  }

  // 5. After restart: AppA is reset to unanswered; AppB is completely untouched.
  {
    const auto a_after = RunHelper(app_a_exe, {L"read"});
    EXPECT_EQ(a_after.exit_code, static_cast<DWORD>(0));
    auto kv_a = ParseKeyValues(a_after.stdout_text);
    EXPECT_EQ(kv_a["answered"], std::string("0"));
    EXPECT_EQ(kv_a["checks"], std::string("0"));
    EXPECT_EQ(kv_a["downloads"], std::string("0"));
    EXPECT_EQ(kv_a["skipped"], std::string(""));
    EXPECT_EQ(kv_a["interval"], std::string("0"));
    EXPECT_EQ(kv_a["ui_interval"], std::string("86400"));

    const auto b_after = RunHelper(app_b_exe, {L"read"});
    EXPECT_EQ(b_after.exit_code, static_cast<DWORD>(0));
    auto kv_b = ParseKeyValues(b_after.stdout_text);
    EXPECT_EQ(kv_b["answered"], std::string("1"));
    EXPECT_EQ(kv_b["checks"], std::string("1"));
    EXPECT_EQ(kv_b["downloads"], std::string("0"));
    EXPECT_EQ(kv_b["skipped"], std::string("9.0.0"));
  }
}

DAZZLE_TEST(windows_preferred_languages_and_wording_fallback) {
  // 1. Multi-sz parser -> UiStringsFor wording selection for zh-Hans, en, and unsupported tags.
  {
    const wchar_t zh_buf[] = L"zh-Hans-CN\0en-US\0";
    const auto zh_langs = dazzle_updater::internal::ParseWindowsPreferredLanguagesBuffer(
        zh_buf, sizeof(zh_buf) / sizeof(wchar_t));
    EXPECT_EQ(zh_langs.size(), static_cast<size_t>(2));
    EXPECT_EQ(zh_langs[0], std::string("zh-Hans-CN"));
    EXPECT_EQ(zh_langs[1], std::string("en-US"));
    EXPECT_EQ(std::string(dazzle_updater::internal::UiStringsFor(zh_langs).software_update),
              std::string("软件更新"));

    const wchar_t en_buf[] = L"en-US\0zh-Hans-CN\0";
    const auto en_langs = dazzle_updater::internal::ParseWindowsPreferredLanguagesBuffer(
        en_buf, sizeof(en_buf) / sizeof(wchar_t));
    EXPECT_EQ(std::string(dazzle_updater::internal::UiStringsFor(en_langs).software_update),
              std::string("Software Update"));

    const wchar_t unsupported_buf[] = L"ja-JP\0fr-FR\0";
    const auto unsupported_langs = dazzle_updater::internal::ParseWindowsPreferredLanguagesBuffer(
        unsupported_buf, sizeof(unsupported_buf) / sizeof(wchar_t));
    EXPECT_EQ(std::string(dazzle_updater::internal::UiStringsFor(unsupported_langs).software_update),
              std::string("Software Update"));

    const wchar_t hant_buf[] = L"zh-Hant-TW\0";
    const auto hant_langs = dazzle_updater::internal::ParseWindowsPreferredLanguagesBuffer(
        hant_buf, sizeof(hant_buf) / sizeof(wchar_t));
    EXPECT_EQ(std::string(dazzle_updater::internal::UiStringsFor(hant_langs).software_update),
              std::string("Software Update"));

    const wchar_t fallback_to_zh_buf[] = L"ja-JP\0zh-CN\0";
    const auto fallback_to_zh = dazzle_updater::internal::ParseWindowsPreferredLanguagesBuffer(
        fallback_to_zh_buf, sizeof(fallback_to_zh_buf) / sizeof(wchar_t));
    EXPECT_EQ(std::string(dazzle_updater::internal::UiStringsFor(fallback_to_zh).software_update),
              std::string("软件更新"));
  }

  // 2. Real Win32 MUI query returns non-empty system/user preferred languages.
  ScopedThreadPreferredLanguages thread_langs;
  thread_langs.Clear();
  const auto os_langs = dazzle_updater::UiPreferredLanguages();
  EXPECT_FALSE(os_langs.empty());

  // 3. Live Win32 SetThreadPreferredUILanguages -> UiPreferredLanguages -> UiStringsFor.
  if (thread_langs.Set({L"zh-Hans-CN"})) {
    const auto langs = dazzle_updater::UiPreferredLanguages();
    EXPECT_FALSE(langs.empty());
    EXPECT_EQ(std::string(dazzle_updater::internal::UiStringsFor(langs).software_update),
              std::string("软件更新"));
  }
  if (thread_langs.Set({L"en-US"})) {
    const auto langs = dazzle_updater::UiPreferredLanguages();
    EXPECT_FALSE(langs.empty());
    EXPECT_EQ(std::string(dazzle_updater::internal::UiStringsFor(langs).software_update),
              std::string("Software Update"));
  }
  if (thread_langs.Set({L"ja-JP"})) {
    const auto langs = dazzle_updater::UiPreferredLanguages();
    EXPECT_FALSE(langs.empty());
    EXPECT_EQ(std::string(dazzle_updater::internal::UiStringsFor(langs).software_update),
              std::string("Software Update"));
  }
  thread_langs.Clear();

  // 4. Fresh-process GetUiStrings() end-to-end verification (no static cache from parent).
  const std::filesystem::path helper = std::filesystem::path(DAZZLE_WIN_PREFS_HELPER_PATH);
  struct LangCase {
    const wchar_t* tag;
    const char* expected_title;
  };
  const LangCase cases[] = {
      {L"zh-CN", "软件更新"},
      {L"en-US", "Software Update"},
      {L"ja-JP", "Software Update"},
  };
  for (const auto& item : cases) {
    const auto out = RunHelper(helper, {L"lang", item.tag});
    if (out.exit_code == 0) {
      auto kv = ParseKeyValues(out.stdout_text);
      EXPECT_EQ(kv["software_update"], std::string(item.expected_title));
    } else {
      // Exit 3 means Windows rejected an uninstalled language pack on this machine; any
      // other exit code is a real test failure.
      EXPECT_EQ(out.exit_code, static_cast<DWORD>(3));
    }
  }
}
