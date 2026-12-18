#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "../../foundation/updater_ui_preferences.h"

// Internal helpers for Windows's preferences seam (used by updater_ui_preferences_windows.cpp
// and its unit tests). Never exposed in the public C++ or C ABI headers.

namespace dazzle_updater {
namespace internal {

/// Builds the HKCU subkey path for an application's UpdaterUI preferences:
///   `Software\<CompanyName>\<AppName>\dazzle_updater` when `company_name` is non-empty, or
///   `Software\<AppName>\dazzle_updater` otherwise.
/// Path segments are sanitized so invalid registry key characters cannot escape the subkey.
std::wstring BuildWindowsPreferencesSubkey(const std::string& company_name,
                                           const std::string& app_name);

/// The HKCU subkey path for the running executable.
std::wstring DefaultWindowsPreferencesSubkey();

/// Creates a preferences store backed by `HKEY_CURRENT_USER\<subkey>`.
std::unique_ptr<UiPreferencesStore> CreateWindowsRegistryPreferencesStore(
    const std::wstring& subkey);

/// Parses a Win32 double-null-terminated (`PZZWSTR`) language list into UTF-8 BCP-47 tags.
std::vector<std::string> ParseWindowsPreferredLanguagesBuffer(const wchar_t* multi_sz,
                                                              size_t wchar_count);

}  // namespace internal
}  // namespace dazzle_updater
