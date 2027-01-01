// Self-contained silent Windows EXE installer fixture for dazzle_updater E2E tests.
//
// The E2E harness embeds the v2.0.0 DazzleUpdaterE2E.exe binary into RT_RCDATA resource
// 101 and version-marker.txt into RT_RCDATA resource 102 via UpdateResourceW before
// signing the resulting single-file installer with Ed25519.
//
// Supported flags (passed through release index `installerArguments` -> ShellExecuteExW):
//   /SILENT                    silent mode marker
//   /DIR=<path>                target installation directory
//   /LOG=<path>                diagnostic log file path
//   /STATUS=<path>             JSON status file written atomically on exit
//   /MODE=<install|cancel|fail>
//   /RELAUNCH_URL=<url>        feed URL passed to the relaunched v2.0.0 binary
//   /RELAUNCH_KEY=<key>        Ed25519 public key passed to the relaunched v2.0.0 binary
//   /RELAUNCH_LOG=<path>       stdout/stderr capture file for the relaunched v2.0.0 binary

#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr WORD kResourcePayloadApp = 101;
constexpr WORD kResourcePayloadMarker = 102;

std::string Narrow(const std::wstring& value) {
  if (value.empty()) {
    return std::string();
  }
  const int length = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                         static_cast<int>(value.size()), nullptr, 0, nullptr,
                                         nullptr);
  if (length <= 0) {
    return std::string();
  }
  std::string utf8(static_cast<size_t>(length), '\0');
  WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), utf8.data(),
                      length, nullptr, nullptr);
  return utf8;
}

std::string EscapeJson(const std::string& input) {
  std::string out;
  out.reserve(input.size() + 8);
  for (char c : input) {
    switch (c) {
      case '\\':
        out += "\\\\";
        break;
      case '"':
        out += "\\\"";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        out.push_back(c);
        break;
    }
  }
  return out;
}

void AppendLog(const std::wstring& log_path, const std::string& line) {
  if (log_path.empty()) {
    return;
  }
  HANDLE file = CreateFileW(log_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  const std::string text = line + "\r\n";
  DWORD written = 0;
  WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
  CloseHandle(file);
}

bool WriteBytesToFile(const std::wstring& path, const void* data, size_t size, DWORD* last_error) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    if (last_error != nullptr) {
      *last_error = GetLastError();
    }
    return false;
  }
  const auto* ptr = static_cast<const unsigned char*>(data);
  size_t remaining = size;
  while (remaining > 0) {
    const DWORD chunk = remaining > 65536 ? 65536 : static_cast<DWORD>(remaining);
    DWORD written = 0;
    if (!WriteFile(file, ptr, chunk, &written, nullptr) || written != chunk) {
      if (last_error != nullptr) {
        *last_error = GetLastError();
      }
      CloseHandle(file);
      return false;
    }
    ptr += written;
    remaining -= written;
  }
  FlushFileBuffers(file);
  CloseHandle(file);
  if (last_error != nullptr) {
    *last_error = ERROR_SUCCESS;
  }
  return true;
}

void WriteStatusAtomic(const std::wstring& status_path, const std::string& mode, DWORD exit_code,
                       DWORD win32_error, const std::string& reason, bool relaunched,
                       DWORD relaunch_exit_code) {
  if (status_path.empty()) {
    return;
  }
  std::string json = "{";
  json += "\"mode\":\"" + EscapeJson(mode) + "\",";
  json += "\"exitCode\":" + std::to_string(exit_code) + ",";
  json += "\"win32Error\":" + std::to_string(win32_error) + ",";
  json += "\"reason\":\"" + EscapeJson(reason) + "\",";
  json += "\"relaunched\":" + std::string(relaunched ? "true" : "false") + ",";
  json += "\"relaunchExitCode\":" + std::to_string(relaunch_exit_code);
  json += "}\n";

  const std::wstring tmp_path = status_path + L".tmp";
  DWORD err = 0;
  if (WriteBytesToFile(tmp_path, json.data(), json.size(), &err)) {
    MoveFileExW(tmp_path.c_str(), status_path.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
  }
}

bool LoadEmbeddedResource(WORD resource_id, const void** data_out, size_t* size_out) {
  HMODULE module = GetModuleHandleW(nullptr);
  HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(resource_id), MAKEINTRESOURCEW(10));
  if (res == nullptr) {
    return false;
  }
  const DWORD size = SizeofResource(module, res);
  HGLOBAL loaded = LoadResource(module, res);
  if (loaded == nullptr || size == 0) {
    return false;
  }
  const void* ptr = LockResource(loaded);
  if (ptr == nullptr) {
    return false;
  }
  *data_out = ptr;
  *size_out = static_cast<size_t>(size);
  return true;
}

bool ParseOption(const std::wstring& arg, const std::wstring& prefix, std::wstring* value) {
  if (arg.size() >= prefix.size() &&
      _wcsnicmp(arg.c_str(), prefix.c_str(), prefix.size()) == 0) {
    *value = arg.substr(prefix.size());
    return true;
  }
  return false;
}

bool LaunchAndCapture(const std::wstring& exe_path, const std::wstring& relaunch_url,
                      const std::wstring& relaunch_key, const std::wstring& relaunch_log,
                      DWORD* exit_code_out, DWORD* win32_error_out) {
  HANDLE log_handle = INVALID_HANDLE_VALUE;
  SECURITY_ATTRIBUTES sa = {};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  if (!relaunch_log.empty()) {
    log_handle = CreateFileW(relaunch_log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  }

  std::wstring cmd = L"\"" + exe_path + L"\"";
  if (!relaunch_url.empty()) {
    cmd += L" \"" + relaunch_url + L"\"";
  }
  if (!relaunch_key.empty()) {
    cmd += L" \"" + relaunch_key + L"\"";
  }
  std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
  mutable_cmd.push_back(L'\0');

  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  if (log_handle != INVALID_HANDLE_VALUE) {
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = log_handle;
    si.hStdError = log_handle;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  }

  PROCESS_INFORMATION pi = {};
  const BOOL ok = CreateProcessW(exe_path.c_str(), mutable_cmd.data(), nullptr, nullptr,
                                 log_handle != INVALID_HANDLE_VALUE ? TRUE : FALSE,
                                 CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  if (log_handle != INVALID_HANDLE_VALUE) {
    CloseHandle(log_handle);
  }
  if (!ok) {
    if (win32_error_out != nullptr) {
      *win32_error_out = GetLastError();
    }
    return false;
  }

  WaitForSingleObject(pi.hProcess, 30000);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (exit_code_out != nullptr) {
    *exit_code_out = code;
  }
  if (win32_error_out != nullptr) {
    *win32_error_out = ERROR_SUCCESS;
  }
  return true;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argv == nullptr) {
    return ERROR_INVALID_PARAMETER;
  }

  std::wstring target_dir;
  std::wstring log_path;
  std::wstring status_path;
  std::wstring mode = L"install";
  std::wstring relaunch_url;
  std::wstring relaunch_key;
  std::wstring relaunch_log;
  bool silent = false;

  for (int i = 1; i < argc; ++i) {
    const std::wstring arg = argv[i];
    if (_wcsicmp(arg.c_str(), L"/SILENT") == 0) {
      silent = true;
    } else if (ParseOption(arg, L"/DIR=", &target_dir)) {
    } else if (ParseOption(arg, L"/LOG=", &log_path)) {
    } else if (ParseOption(arg, L"/STATUS=", &status_path)) {
    } else if (ParseOption(arg, L"/MODE=", &mode)) {
    } else if (ParseOption(arg, L"/RELAUNCH_URL=", &relaunch_url)) {
    } else if (ParseOption(arg, L"/RELAUNCH_KEY=", &relaunch_key)) {
    } else if (ParseOption(arg, L"/RELAUNCH_LOG=", &relaunch_log)) {
    }
  }
  LocalFree(argv);

  const std::string mode_utf8 = Narrow(mode);
  AppendLog(log_path, "exe_installer: started mode=" + mode_utf8 +
                          " silent=" + std::string(silent ? "1" : "0") +
                          " dir=" + Narrow(target_dir));

  if (_wcsicmp(mode.c_str(), L"cancel") == 0) {
    AppendLog(log_path, "exe_installer: user cancelled installation (1223)");
    WriteStatusAtomic(status_path, mode_utf8, ERROR_CANCELLED, ERROR_CANCELLED,
                      "user cancelled installer", false, 0);
    return ERROR_CANCELLED;
  }

  if (_wcsicmp(mode.c_str(), L"fail") == 0) {
    AppendLog(log_path, "exe_installer: simulated fatal installer failure (1603)");
    WriteStatusAtomic(status_path, mode_utf8, ERROR_INSTALL_FAILURE, ERROR_INSTALL_FAILURE,
                      "simulated installer failure", false, 0);
    return ERROR_INSTALL_FAILURE;
  }

  if (target_dir.empty()) {
    AppendLog(log_path, "exe_installer: missing /DIR parameter");
    WriteStatusAtomic(status_path, mode_utf8, ERROR_INVALID_PARAMETER, ERROR_INVALID_PARAMETER,
                      "missing /DIR parameter", false, 0);
    return ERROR_INVALID_PARAMETER;
  }

  const void* app_data = nullptr;
  size_t app_size = 0;
  if (!LoadEmbeddedResource(kResourcePayloadApp, &app_data, &app_size)) {
    const DWORD err = GetLastError();
    AppendLog(log_path, "exe_installer: embedded payload app resource missing (error " +
                            std::to_string(err) + ")");
    WriteStatusAtomic(status_path, mode_utf8, ERROR_RESOURCE_DATA_NOT_FOUND, err,
                      "missing embedded application payload", false, 0);
    return ERROR_RESOURCE_DATA_NOT_FOUND;
  }

  const void* marker_data = nullptr;
  size_t marker_size = 0;
  const bool has_marker = LoadEmbeddedResource(kResourcePayloadMarker, &marker_data, &marker_size);

  if (!CreateDirectoryW(target_dir.c_str(), nullptr)) {
    const DWORD err = GetLastError();
    if (err != ERROR_ALREADY_EXISTS) {
      AppendLog(log_path, "exe_installer: cannot create target dir (error " + std::to_string(err) +
                              ")");
      WriteStatusAtomic(status_path, mode_utf8, err, err, "cannot create target directory", false,
                        0);
      return static_cast<int>(err);
    }
  }

  const std::wstring target_exe = target_dir + L"\\DazzleUpdaterE2E.exe";
  const std::wstring staged_exe = target_dir + L"\\DazzleUpdaterE2E.exe.new";
  const std::wstring backup_exe = target_dir + L"\\DazzleUpdaterE2E.exe.bak";
  const std::wstring marker_path = target_dir + L"\\version-marker.txt";

  DWORD write_err = ERROR_SUCCESS;
  if (!WriteBytesToFile(staged_exe, app_data, app_size, &write_err)) {
    AppendLog(log_path, "exe_installer: failed writing staged executable (error " +
                            std::to_string(write_err) + ")");
    WriteStatusAtomic(status_path, mode_utf8, write_err, write_err,
                      "cannot write to target directory", false, 0);
    return static_cast<int>(write_err);
  }

  // Wait for the running v1.0.0 executable to exit and release its image lock, then swap
  // atomically with backup/rollback so an access error never leaves the app broken.
  bool replaced = false;
  DWORD swap_err = ERROR_SUCCESS;
  for (int attempt = 0; attempt < 150; ++attempt) {
    const bool had_existing = GetFileAttributesW(target_exe.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (had_existing) {
      DeleteFileW(backup_exe.c_str());
      if (!MoveFileExW(target_exe.c_str(), backup_exe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        swap_err = GetLastError();
        if (swap_err == ERROR_ACCESS_DENIED || swap_err == ERROR_SHARING_VIOLATION) {
          Sleep(100);
          continue;
        }
        break;
      }
    }

    if (MoveFileExW(staged_exe.c_str(), target_exe.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      if (had_existing) {
        DeleteFileW(backup_exe.c_str());
      }
      replaced = true;
      break;
    }

    swap_err = GetLastError();
    if (had_existing) {
      MoveFileExW(backup_exe.c_str(), target_exe.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    if (swap_err == ERROR_ACCESS_DENIED || swap_err == ERROR_SHARING_VIOLATION) {
      Sleep(100);
      continue;
    }
    break;
  }

  if (!replaced) {
    DeleteFileW(staged_exe.c_str());
    AppendLog(log_path, "exe_installer: failed replacing executable (error " +
                            std::to_string(swap_err) + ")");
    WriteStatusAtomic(status_path, mode_utf8, swap_err, swap_err,
                      "cannot replace target executable", false, 0);
    return static_cast<int>(swap_err);
  }

  if (has_marker) {
    DWORD marker_err = ERROR_SUCCESS;
    if (!WriteBytesToFile(marker_path, marker_data, marker_size, &marker_err)) {
      AppendLog(log_path, "exe_installer: failed writing version-marker.txt (error " +
                              std::to_string(marker_err) + ")");
      WriteStatusAtomic(status_path, mode_utf8, marker_err, marker_err,
                        "cannot write version marker", false, 0);
      return static_cast<int>(marker_err);
    }
  }

  AppendLog(log_path, "exe_installer: replaced executable successfully");

  bool relaunched = false;
  DWORD relaunch_exit_code = 0;
  if (!relaunch_url.empty()) {
    DWORD launch_err = ERROR_SUCCESS;
    if (LaunchAndCapture(target_exe, relaunch_url, relaunch_key, relaunch_log, &relaunch_exit_code,
                         &launch_err)) {
      relaunched = true;
      AppendLog(log_path, "exe_installer: relaunched upgraded app exitCode=" +
                              std::to_string(relaunch_exit_code));
    } else {
      AppendLog(log_path, "exe_installer: failed to relaunch upgraded app (error " +
                              std::to_string(launch_err) + ")");
      WriteStatusAtomic(status_path, mode_utf8, launch_err, launch_err,
                        "failed to relaunch upgraded app", false, 1);
      return static_cast<int>(launch_err);
    }
  }

  WriteStatusAtomic(status_path, mode_utf8, ERROR_SUCCESS, ERROR_SUCCESS, "ok", relaunched,
                    relaunch_exit_code);
  return 0;
}
