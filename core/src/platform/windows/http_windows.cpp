#include "../../foundation/http.h"

#include <windows.h>
#include <winhttp.h>

#include <cstdio>
#include <string>
#include <vector>

// Windows's HTTP seam (../../specs/updater.md, "平台可用性"): one blocking GET through
// WinHTTP, which every Windows ships. Supports Range/If-Range resumption, redirects,
// response metadata, progress on the calling thread, and cancellation.

namespace dazzle_updater {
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

/// Closes a WinHTTP handle when the transfer leaves its scope, whichever way it leaves.
class Handle {
 public:
  explicit Handle(HINTERNET handle) : handle_(handle) {}
  ~Handle() {
    if (handle_ != nullptr) {
      WinHttpCloseHandle(handle_);
    }
  }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  HINTERNET get() const { return handle_; }
  explicit operator bool() const { return handle_ != nullptr; }

 private:
  HINTERNET handle_;
};

/// Calls the progress callback, if the caller installed one: an empty HttpProgress (the
/// release index fetch) must not be invoked.
bool ReportProgress(const HttpProgress& progress, int64_t received, int64_t total) {
  return !progress || progress(received, total);
}

std::string QueryHeaderString(HINTERNET request, DWORD info_level, const wchar_t* custom_name) {
  DWORD bytes = 0;
  WinHttpQueryHeaders(request, info_level, custom_name, WINHTTP_NO_OUTPUT_BUFFER, &bytes,
                      WINHTTP_NO_HEADER_INDEX);
  if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes == 0) {
    return "";
  }
  std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 1, L'\0');
  if (!WinHttpQueryHeaders(request, info_level, custom_name, buffer.data(), &bytes,
                           WINHTTP_NO_HEADER_INDEX)) {
    return "";
  }
  size_t length = bytes / sizeof(wchar_t);
  while (length > 0 && buffer[length - 1] == L'\0') {
    --length;
  }
  return Narrow(std::wstring(buffer.data(), length));
}

/// The system's text for a WinHTTP or Win32 error, in English words where it has them.
std::string Describe(DWORD code) {
  wchar_t* buffer = nullptr;
  const DWORD length = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      GetModuleHandleW(L"winhttp.dll"), code, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
      reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
  std::string text = "error " + std::to_string(code);
  if (length > 0 && buffer != nullptr) {
    std::wstring wide(buffer, length);
    while (!wide.empty() && (wide.back() == L'\r' || wide.back() == L'\n' || wide.back() == L' ')) {
      wide.pop_back();
    }
    text += " (" + Narrow(wide) + ")";
  }
  if (buffer != nullptr) {
    LocalFree(buffer);
  }
  return text;
}

class WindowsHttpImpl final : public HttpClient::Impl {
 public:
  HttpResult Get(const std::string& url, const std::string& destination_path,
                 const HttpProgress& progress, const HttpRequestOptions& options) override {
    HttpResult result;
    auto network_failure = [&result](const std::string& what) {
      result.error = what + ": " + Describe(GetLastError());
      result.error_code = "network";
      return result;
    };

    const std::wstring wide_url = Widen(url);
    URL_COMPONENTS parts = {};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide_url.c_str(), 0, 0, &parts)) {
      return network_failure("the address cannot be parsed");
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (path.empty()) {
      path = L"/";
    }

    Handle session(WinHttpOpen(L"dazzle_updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
      return network_failure("cannot start an HTTP session");
    }
    WinHttpSetTimeouts(session.get(), 30000, 30000, 30000, 60000);
    Handle connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
    if (!connection) {
      return network_failure("cannot connect to the server");
    }
    const DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    Handle request(WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!request) {
      return network_failure("cannot start an HTTP request");
    }
    for (const HttpHeader& header : options.headers) {
      const std::wstring line = Widen(header.name + ": " + header.value + "\r\n");
      if (!WinHttpAddRequestHeaders(request.get(), line.c_str(), static_cast<DWORD>(line.size()),
                                    WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
        return network_failure("cannot set HTTP request headers");
      }
    }
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
      return network_failure("the transfer failed");
    }

    DWORD status = 0;
    DWORD status_size = sizeof(status);
    WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                        WINHTTP_NO_HEADER_INDEX);
    result.status_code = static_cast<int>(status);
    result.etag = QueryHeaderString(request.get(), WINHTTP_QUERY_ETAG, WINHTTP_HEADER_NAME_BY_INDEX);
    result.last_modified =
        QueryHeaderString(request.get(), WINHTTP_QUERY_LAST_MODIFIED, WINHTTP_HEADER_NAME_BY_INDEX);
    result.content_range =
        QueryHeaderString(request.get(), WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX);
    const std::string accept_ranges =
        QueryHeaderString(request.get(), WINHTTP_QUERY_ACCEPT_RANGES, WINHTTP_HEADER_NAME_BY_INDEX);
    result.accept_ranges_bytes = status == 206 || AcceptRangesHasBytes(accept_ranges);

    if (status < 200 || status >= 300) {
      result.error = status != 0 ? "the server answered with HTTP " + std::to_string(status)
                                 : "the server did not answer";
      result.error_code = "network";
      return result;
    }

    // Content-Length as a string: the numeric query is 32-bit, and an installer may not be.
    int64_t expected_body_length = 0;
    const std::string length_text = QueryHeaderString(request.get(), WINHTTP_QUERY_CONTENT_LENGTH,
                                                      WINHTTP_HEADER_NAME_BY_INDEX);
    if (!length_text.empty()) {
      expected_body_length = _strtoi64(length_text.c_str(), nullptr, 10);
      if (expected_body_length < 0) {
        expected_body_length = 0;
      }
    }
    result.content_length = expected_body_length;

    int64_t base_offset = 0;
    int64_t total_size = expected_body_length;
    HANDLE file = INVALID_HANDLE_VALUE;
    const std::wstring wide_dest = Widen(destination_path);
    if (!destination_path.empty()) {
      if (status == 206) {
        int64_t cr_start = 0;
        int64_t cr_end = 0;
        int64_t cr_total = 0;
        if (options.resume_from <= 0 ||
            !ParseContentRange(result.content_range, &cr_start, &cr_end, &cr_total) ||
            cr_start != options.resume_from) {
          result.error = "server returned HTTP 206 with an incompatible Content-Range";
          result.error_code = "network";
          return result;
        }
        file = CreateFileW(wide_dest.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
        LARGE_INTEGER seek_pos = {};
        seek_pos.QuadPart = options.resume_from;
        if (file == INVALID_HANDLE_VALUE ||
            !SetFilePointerEx(file, seek_pos, nullptr, FILE_BEGIN) || !SetEndOfFile(file)) {
          const DWORD err = GetLastError();
          if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
          }
          result.error = "cannot write the download to " + destination_path;
          result.error_code =
              (err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL) ? "disk-space"
                                                                        : "permission";
          return result;
        }
        result.resumed = true;
        base_offset = options.resume_from;
        total_size = cr_total > 0
                         ? cr_total
                         : (expected_body_length > 0 ? base_offset + expected_body_length : 0);
      } else {
        file = CreateFileW(wide_dest.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
          const DWORD err = GetLastError();
          result.error = "cannot write the download to " + destination_path;
          result.error_code =
              (err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL) ? "disk-space"
                                                                        : "permission";
          return result;
        }
      }
    }
    result.total_size = total_size;

    auto finish_file = [&file, &wide_dest, &result](bool keep_file) {
      if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        if (!keep_file) {
          DeleteFileW(wide_dest.c_str());
          result.file_size = 0;
        }
      }
    };

    std::string body;
    std::vector<char> buffer(64 * 1024);
    int64_t transferred = 0;
    if (!ReportProgress(progress, base_offset, total_size)) {
      finish_file(false);
      result.error = "the transfer was cancelled";
      result.error_code = "cancelled";
      return result;
    }
    for (;;) {
      DWORD read = 0;
      if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()),
                           &read)) {
        result.bytes_transferred = transferred;
        result.file_size = file != INVALID_HANDLE_VALUE ? (base_offset + transferred) : 0;
        finish_file(options.preserve_partial_on_error);
        return network_failure("the transfer failed");
      }
      if (read == 0) {
        break;
      }
      if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        if (!WriteFile(file, buffer.data(), read, &written, nullptr) || written != read) {
          const DWORD err = GetLastError();
          result.bytes_transferred = transferred;
          result.file_size = base_offset + transferred;
          finish_file(options.preserve_partial_on_error);
          if (err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL) {
            result.error = "insufficient disk space while writing " + destination_path;
            result.error_code = "disk-space";
          } else {
            result.error = "cannot write the download to " + destination_path;
            result.error_code = "permission";
          }
          return result;
        }
      } else {
        body.append(buffer.data(), read);
      }
      transferred += read;
      if (!ReportProgress(progress, base_offset + transferred, total_size)) {
        result.bytes_transferred = transferred;
        finish_file(false);
        result.error = "the transfer was cancelled";
        result.error_code = "cancelled";
        return result;
      }
    }

    result.bytes_transferred = transferred;
    result.file_size = file != INVALID_HANDLE_VALUE ? (base_offset + transferred) : 0;
    if (expected_body_length > 0 && transferred < expected_body_length) {
      result.truncated_transfer = true;
      finish_file(options.preserve_partial_on_error);
      result.error = "the transfer ended early";
      result.error_code = "network";
      return result;
    }

    finish_file(true);
    result.ok = true;
    if (destination_path.empty()) {
      result.body = std::move(body);
    }
    return result;
  }
};

}  // namespace

bool HttpIsAvailable() {
  return true;
}

HttpClient::HttpClient() : pimpl_(std::make_unique<WindowsHttpImpl>()) {}

HttpClient::~HttpClient() = default;

}  // namespace dazzle_updater
