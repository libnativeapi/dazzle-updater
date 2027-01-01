#include "updater_ui_preferences_windows.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../../foundation/system.h"

// Windows's preferences store (../../specs/updater-ui.md, "用户偏好"):
//   HKCU\Software\{CompanyName}\{AppName}\dazzle_updater
// (or HKCU\Software\{AppName}\dazzle_updater when VERSIONINFO carries no CompanyName).
//
// An absent `AutomaticChecks` value means "not answered yet", while a DWORD of 0 means
// the user explicitly refused automatic checks; `ResetPreferences()` removes the three
// values so the one-time permission prompt runs again without touching unrelated values.

namespace dazzle_updater {
namespace {

const wchar_t* const kAutomaticChecksValue = L"AutomaticChecks";
const wchar_t* const kAutomaticDownloadsValue = L"AutomaticDownloads";
const wchar_t* const kSkippedVersionValue = L"SkippedVersion";
const wchar_t* const kCheckIntervalValue = L"CheckInterval";
const wchar_t* const kLastCheckTimeValue = L"LastCheckTime";
const wchar_t* const kConsecutiveCheckFailuresValue = L"ConsecutiveCheckFailures";
const wchar_t* const kNextRetryTimeValue = L"NextRetryTime";
const wchar_t* const kSnoozeUntilValue = L"SnoozeUntil";
const wchar_t* const kSnoozedVersionValue = L"SnoozedVersion";
constexpr size_t kMaxSegmentLength = 200;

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

std::string Narrow(const std::wstring& value) {
  if (value.empty()) {
    return std::string();
  }
  const int length = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                                         nullptr, 0, nullptr, nullptr);
  if (length <= 0) {
    return std::string();
  }
  std::string utf8(static_cast<size_t>(length), '\0');
  WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), utf8.data(),
                      length, nullptr, nullptr);
  return utf8;
}

std::wstring ExecutablePath() {
  std::vector<wchar_t> buffer(MAX_PATH);
  for (;;) {
    const DWORD length =
        GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) {
      return std::wstring();
    }
    if (length < buffer.size()) {
      return std::wstring(buffer.data(), length);
    }
    buffer.resize(buffer.size() * 2);
  }
}

std::string VersionInfoString(const wchar_t* name) {
  const std::wstring path = ExecutablePath();
  if (path.empty()) {
    return "";
  }
  DWORD ignored = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
  if (size == 0) {
    return "";
  }
  std::vector<unsigned char> data(size);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) {
    return "";
  }
  struct Translation {
    WORD language;
    WORD code_page;
  };
  Translation* translations = nullptr;
  UINT translations_size = 0;
  if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation",
                      reinterpret_cast<void**>(&translations), &translations_size) ||
      translations_size < sizeof(Translation)) {
    return "";
  }
  wchar_t key[64];
  swprintf(key, 64, L"\\StringFileInfo\\%04x%04x\\%s", translations[0].language,
           translations[0].code_page, name);
  wchar_t* value = nullptr;
  UINT value_length = 0;
  if (!VerQueryValueW(data.data(), key, reinterpret_cast<void**>(&value), &value_length) ||
      value == nullptr || value_length == 0) {
    return "";
  }
  std::wstring text(value);
  while (!text.empty() && text.back() == L' ') {
    text.pop_back();
  }
  return Narrow(text);
}

std::wstring SanitizeSegment(const std::string& raw) {
  std::wstring wide = Widen(raw);
  size_t begin = 0;
  while (begin < wide.size() && std::iswspace(wide[begin]) != 0) {
    ++begin;
  }
  size_t end = wide.size();
  while (end > begin && std::iswspace(wide[end - 1]) != 0) {
    --end;
  }
  wide = wide.substr(begin, end - begin);
  if (wide.empty()) {
    return std::wstring();
  }
  std::wstring safe;
  safe.reserve(wide.size());
  for (wchar_t ch : wide) {
    if (ch == L'\\' || ch == L'/' || static_cast<unsigned int>(ch) <= 0x1Fu) {
      safe.push_back(L'_');
    } else {
      safe.push_back(ch);
    }
    if (safe.size() >= kMaxSegmentLength) {
      break;
    }
  }
  if (safe == L"." || safe == L"..") {
    return std::wstring(safe.size(), L'_');
  }
  return safe;
}

bool ReadRegistryDword(HKEY key, const wchar_t* name, DWORD* out) {
  DWORD type = 0;
  DWORD value = 0;
  DWORD size = sizeof(value);
  if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(&value), &size) !=
          ERROR_SUCCESS ||
      type != REG_DWORD || size != sizeof(value)) {
    return false;
  }
  *out = value;
  return true;
}

bool ReadRegistryInt64(HKEY key, const wchar_t* name, int64_t* out) {
  DWORD type = 0;
  uint64_t qword = 0;
  DWORD size = sizeof(qword);
  if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(&qword), &size) !=
      ERROR_SUCCESS) {
    return false;
  }
  if (type == REG_QWORD && size == sizeof(qword)) {
    const int64_t signed_value = static_cast<int64_t>(qword);
    *out = signed_value > 0 ? signed_value : 0;
    return true;
  }
  if (type == REG_DWORD && size == sizeof(DWORD)) {
    DWORD dword = 0;
    memcpy(&dword, &qword, sizeof(dword));
    *out = static_cast<int64_t>(dword);
    return true;
  }
  return false;
}

bool ReadRegistryString(HKEY key, const wchar_t* name, std::string* out) {
  DWORD type = 0;
  DWORD bytes = 0;
  if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
      type != REG_SZ) {
    return false;
  }
  if (bytes == 0) {
    out->clear();
    return true;
  }
  std::vector<wchar_t> buffer((bytes + sizeof(wchar_t) - 1) / sizeof(wchar_t), L'\0');
  DWORD read_bytes = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
  if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(buffer.data()),
                       &read_bytes) != ERROR_SUCCESS ||
      type != REG_SZ) {
    return false;
  }
  size_t length = read_bytes / sizeof(wchar_t);
  while (length > 0 && buffer[length - 1] == L'\0') {
    --length;
  }
  *out = Narrow(std::wstring(buffer.data(), length));
  return true;
}

void WriteRegistryDword(HKEY key, const wchar_t* name, DWORD data) {
  RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&data), sizeof(data));
}

void WriteRegistryBool(HKEY key, const wchar_t* name, bool value) {
  WriteRegistryDword(key, name, value ? 1u : 0u);
}

void WriteRegistryOptionalInt64(HKEY key, const wchar_t* name, int64_t value) {
  if (value > 0) {
    const uint64_t data = static_cast<uint64_t>(value);
    RegSetValueExW(key, name, 0, REG_QWORD, reinterpret_cast<const BYTE*>(&data), sizeof(data));
  } else {
    RegDeleteValueW(key, name);
  }
}

void WriteRegistryString(HKEY key, const wchar_t* name, const std::string& value) {
  const std::wstring wide = Widen(value);
  const DWORD bytes = static_cast<DWORD>((wide.size() + 1) * sizeof(wchar_t));
  RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(wide.c_str()), bytes);
}

class RegistryPreferencesStore final : public UiPreferencesStore {
 public:
  explicit RegistryPreferencesStore(std::wstring subkey) : subkey_(std::move(subkey)) {}

  UiPreferences Read() override {
    std::lock_guard<std::mutex> lock(mutex_);
    UiPreferences preferences;
    if (subkey_.empty()) {
      return preferences;
    }
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey_.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) {
      return preferences;
    }
    DWORD value = 0;
    if (ReadRegistryDword(key, kAutomaticChecksValue, &value)) {
      preferences.automatic_checks_answered = true;
      preferences.automatic_checks = value != 0;
    }
    if (ReadRegistryDword(key, kAutomaticDownloadsValue, &value)) {
      preferences.automatic_downloads = value != 0;
    }
    ReadRegistryString(key, kSkippedVersionValue, &preferences.skipped_version);
    int64_t int64_value = 0;
    if (ReadRegistryInt64(key, kCheckIntervalValue, &int64_value)) {
      preferences.check_interval_seconds = int64_value;
    }
    if (ReadRegistryInt64(key, kLastCheckTimeValue, &int64_value)) {
      preferences.last_check_time = int64_value;
    }
    if (ReadRegistryDword(key, kConsecutiveCheckFailuresValue, &value)) {
      const uint64_t max_i32 = static_cast<uint64_t>((std::numeric_limits<int32_t>::max)());
      preferences.consecutive_check_failures =
          static_cast<int32_t>(value > max_i32 ? max_i32 : value);
    }
    if (ReadRegistryInt64(key, kNextRetryTimeValue, &int64_value)) {
      preferences.next_retry_time = int64_value;
    }
    if (ReadRegistryInt64(key, kSnoozeUntilValue, &int64_value)) {
      preferences.snooze_until = int64_value;
    }
    ReadRegistryString(key, kSnoozedVersionValue, &preferences.snoozed_version);
    RegCloseKey(key);
    return preferences;
  }

  void Write(const UiPreferences& preferences) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (subkey_.empty()) {
      return;
    }
    const bool all_default = !preferences.automatic_checks_answered &&
                             !preferences.automatic_downloads &&
                             preferences.skipped_version.empty() &&
                             preferences.check_interval_seconds <= 0 &&
                             preferences.last_check_time <= 0 &&
                             preferences.consecutive_check_failures <= 0 &&
                             preferences.next_retry_time <= 0 &&
                             preferences.snooze_until <= 0 &&
                             preferences.snoozed_version.empty();
    HKEY key = nullptr;
    if (all_default) {
      // Do not create a registry key on reset if nothing was ever persisted, and leave
      // unrelated values in the key untouched.
      if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey_.c_str(), 0, KEY_SET_VALUE, &key) !=
          ERROR_SUCCESS) {
        return;
      }
      RegDeleteValueW(key, kAutomaticChecksValue);
      RegDeleteValueW(key, kAutomaticDownloadsValue);
      RegDeleteValueW(key, kSkippedVersionValue);
      RegDeleteValueW(key, kCheckIntervalValue);
      RegDeleteValueW(key, kLastCheckTimeValue);
      RegDeleteValueW(key, kConsecutiveCheckFailuresValue);
      RegDeleteValueW(key, kNextRetryTimeValue);
      RegDeleteValueW(key, kSnoozeUntilValue);
      RegDeleteValueW(key, kSnoozedVersionValue);
      RegCloseKey(key);
      return;
    }
    if (RegCreateKeyExW(HKEY_CURRENT_USER, subkey_.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                        &key, nullptr) != ERROR_SUCCESS) {
      return;
    }
    if (preferences.automatic_checks_answered) {
      WriteRegistryBool(key, kAutomaticChecksValue, preferences.automatic_checks);
    } else {
      RegDeleteValueW(key, kAutomaticChecksValue);
    }
    WriteRegistryBool(key, kAutomaticDownloadsValue, preferences.automatic_downloads);
    if (preferences.skipped_version.empty()) {
      RegDeleteValueW(key, kSkippedVersionValue);
    } else {
      WriteRegistryString(key, kSkippedVersionValue, preferences.skipped_version);
    }
    WriteRegistryOptionalInt64(key, kCheckIntervalValue, preferences.check_interval_seconds);
    WriteRegistryOptionalInt64(key, kLastCheckTimeValue, preferences.last_check_time);
    if (preferences.consecutive_check_failures > 0) {
      WriteRegistryDword(key, kConsecutiveCheckFailuresValue,
                         static_cast<DWORD>(preferences.consecutive_check_failures));
    } else {
      RegDeleteValueW(key, kConsecutiveCheckFailuresValue);
    }
    WriteRegistryOptionalInt64(key, kNextRetryTimeValue, preferences.next_retry_time);
    WriteRegistryOptionalInt64(key, kSnoozeUntilValue, preferences.snooze_until);
    if (preferences.snoozed_version.empty()) {
      RegDeleteValueW(key, kSnoozedVersionValue);
    } else {
      WriteRegistryString(key, kSnoozedVersionValue, preferences.snoozed_version);
    }
    RegCloseKey(key);
  }

 private:
  std::mutex mutex_;
  std::wstring subkey_;
};

using QueryLanguagesFn = BOOL(WINAPI*)(DWORD, PULONG, PZZWSTR, PULONG);

std::vector<std::string> QueryPreferredLanguages(QueryLanguagesFn query, DWORD flags) {
  ULONG count = 0;
  ULONG chars = 0;
  if (!query(flags, &count, nullptr, &chars) || count == 0 || chars == 0) {
    return {};
  }
  std::vector<wchar_t> buffer(chars, L'\0');
  if (!query(flags, &count, buffer.data(), &chars)) {
    return {};
  }
  return internal::ParseWindowsPreferredLanguagesBuffer(buffer.data(), chars);
}

}  // namespace

namespace internal {

std::wstring BuildWindowsPreferencesSubkey(const std::string& company_name,
                                           const std::string& app_name) {
  const std::wstring company = SanitizeSegment(company_name);
  std::wstring app = SanitizeSegment(app_name);
  if (app.empty()) {
    app = L"updater-ui";
  }
  if (!company.empty()) {
    return L"Software\\" + company + L"\\" + app + L"\\dazzle_updater";
  }
  return L"Software\\" + app + L"\\dazzle_updater";
}

std::wstring DefaultWindowsPreferencesSubkey() {
  return BuildWindowsPreferencesSubkey(VersionInfoString(L"CompanyName"), AppNameFromPlatform());
}

std::unique_ptr<UiPreferencesStore> CreateWindowsRegistryPreferencesStore(
    const std::wstring& subkey) {
  return std::make_unique<RegistryPreferencesStore>(subkey);
}

std::vector<std::string> ParseWindowsPreferredLanguagesBuffer(const wchar_t* multi_sz,
                                                              size_t wchar_count) {
  std::vector<std::string> languages;
  if (multi_sz == nullptr || wchar_count == 0) {
    return languages;
  }
  size_t offset = 0;
  while (offset < wchar_count) {
    size_t end = offset;
    while (end < wchar_count && multi_sz[end] != L'\0') {
      ++end;
    }
    if (end == offset) {
      break;  // double-null terminator
    }
    languages.push_back(Narrow(std::wstring(multi_sz + offset, end - offset)));
    offset = end + 1;
  }
  return languages;
}

}  // namespace internal

UiPreferencesStore& GetUiPreferencesStore() {
  static RegistryPreferencesStore store(internal::DefaultWindowsPreferencesSubkey());
  return store;
}

std::vector<std::string> UiPreferredLanguages() {
  // Follow Win32 MUI precedence: explicit thread/process UI language overrides take
  // priority, otherwise use the user's Windows display language list and finally the
  // system default UI language.
  std::vector<std::string> languages =
      QueryPreferredLanguages(&GetThreadPreferredUILanguages,
                              MUI_LANGUAGE_NAME | MUI_THREAD_LANGUAGES);
  if (!languages.empty()) {
    return languages;
  }
  languages = QueryPreferredLanguages(&GetProcessPreferredUILanguages, MUI_LANGUAGE_NAME);
  if (!languages.empty()) {
    return languages;
  }
  languages = QueryPreferredLanguages(&GetUserPreferredUILanguages, MUI_LANGUAGE_NAME);
  if (!languages.empty()) {
    return languages;
  }
  return QueryPreferredLanguages(&GetSystemPreferredUILanguages, MUI_LANGUAGE_NAME);
}

}  // namespace dazzle_updater
