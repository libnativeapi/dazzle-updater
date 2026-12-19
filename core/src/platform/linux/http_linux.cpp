#include "../../foundation/http.h"

#include <curl/curl.h>
#include <fcntl.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>

// Linux's HTTP seam (../../specs/updater.md, "平台可用性"): one blocking GET through
// libcurl, which the build links only when it found the library. Supports Range/If-Range
// resumption, redirects, response metadata, progress on the calling thread, and cancel.

namespace dazzle_updater {
namespace {

bool EqualsIgnoreCase(const std::string& left, const std::string& right) {
  if (left.size() != right.size()) {
    return false;
  }
  for (size_t i = 0; i < left.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(left[i])) !=
        std::tolower(static_cast<unsigned char>(right[i]))) {
      return false;
    }
  }
  return true;
}

std::string TrimAscii(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() &&
         (value[begin] == ' ' || value[begin] == '\t' || value[begin] == '\r' ||
          value[begin] == '\n')) {
    ++begin;
  }
  size_t end = value.size();
  while (end > begin &&
         (value[end - 1] == ' ' || value[end - 1] == '\t' || value[end - 1] == '\r' ||
          value[end - 1] == '\n')) {
    --end;
  }
  return value.substr(begin, end - begin);
}

/// Shared between libcurl's callbacks and the calling thread; libcurl runs the callbacks
/// on that same thread, inside curl_easy_perform(), so nothing here needs a lock.
struct TransferState {
  CURL* curl = nullptr;
  const HttpProgress* progress = nullptr;
  std::string destination_path;
  int64_t resume_from = 0;
  std::string* body = nullptr;
  int file = -1;
  bool file_opened = false;
  bool headers_checked = false;
  bool ignore_body = false;
  bool resumed = false;
  bool accept_ranges_bytes = false;
  bool cancelled = false;
  bool write_failed = false;
  bool disk_full = false;
  bool invalid_range = false;
  int64_t base_offset = 0;
  int64_t transferred = 0;
  int64_t content_length = 0;
  int64_t total_size = 0;
  std::string etag;
  std::string last_modified;
  std::string content_range;
};

bool ReportProgress(const HttpProgress* progress, int64_t received, int64_t total) {
  if (progress == nullptr || !*progress) {
    return true;
  }
  return (*progress)(received, total);
}

size_t HeaderCallback(char* buffer, size_t size, size_t count, void* userdata) {
  TransferState* state = static_cast<TransferState*>(userdata);
  const size_t length = size * count;
  const std::string line(buffer, length);
  if (line.rfind("HTTP/", 0) == 0) {
    // New response (e.g., after a redirect): clear headers from any previous hop.
    state->etag.clear();
    state->last_modified.clear();
    state->content_range.clear();
    state->accept_ranges_bytes = false;
    state->content_length = 0;
    state->total_size = 0;
    return length;
  }
  const size_t colon = line.find(':');
  if (colon == std::string::npos) {
    return length;
  }
  const std::string name = TrimAscii(line.substr(0, colon));
  const std::string value = TrimAscii(line.substr(colon + 1));
  if (EqualsIgnoreCase(name, "ETag")) {
    state->etag = value;
  } else if (EqualsIgnoreCase(name, "Last-Modified")) {
    state->last_modified = value;
  } else if (EqualsIgnoreCase(name, "Content-Range")) {
    state->content_range = value;
  } else if (EqualsIgnoreCase(name, "Accept-Ranges")) {
    state->accept_ranges_bytes = AcceptRangesHasBytes(value);
  } else if (EqualsIgnoreCase(name, "Content-Length")) {
    const long long parsed = std::strtoll(value.c_str(), nullptr, 10);
    if (parsed > 0) {
      state->content_length = static_cast<int64_t>(parsed);
    }
  }
  return length;
}

bool PrepareDestinationOnFirstChunk(TransferState* state) {
  if (state->headers_checked) {
    return true;
  }
  state->headers_checked = true;
  long status = 0;
  curl_easy_getinfo(state->curl, CURLINFO_RESPONSE_CODE, &status);
  if (status == 206) {
    state->accept_ranges_bytes = true;
  }
  if (status < 200 || status >= 300) {
    state->ignore_body = true;
    return true;
  }
  if (state->destination_path.empty()) {
    state->total_size = state->content_length;
    return true;
  }
  if (status == 206) {
    int64_t cr_start = 0;
    int64_t cr_end = 0;
    int64_t cr_total = 0;
    if (state->resume_from <= 0 ||
        !ParseContentRange(state->content_range, &cr_start, &cr_end, &cr_total) ||
        cr_start != state->resume_from) {
      state->invalid_range = true;
      return false;
    }
    state->file = open(state->destination_path.c_str(), O_WRONLY | O_CREAT, 0644);
    if (state->file < 0 || ftruncate(state->file, static_cast<off_t>(state->resume_from)) != 0 ||
        lseek(state->file, static_cast<off_t>(state->resume_from), SEEK_SET) !=
            static_cast<off_t>(state->resume_from)) {
      state->disk_full = (errno == ENOSPC);
      if (state->file >= 0) {
        close(state->file);
        state->file = -1;
      }
      state->write_failed = true;
      return false;
    }
    state->file_opened = true;
    state->resumed = true;
    state->base_offset = state->resume_from;
    state->total_size =
        cr_total > 0 ? cr_total
                     : (state->content_length > 0 ? state->base_offset + state->content_length : 0);
  } else {
    state->file = open(state->destination_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (state->file < 0) {
      state->disk_full = (errno == ENOSPC);
      state->write_failed = true;
      return false;
    }
    state->file_opened = true;
    state->resumed = false;
    state->base_offset = 0;
    state->total_size = state->content_length;
  }
  if (!ReportProgress(state->progress, state->base_offset, state->total_size)) {
    state->cancelled = true;
    return false;
  }
  return true;
}

size_t WriteCallback(char* data, size_t size, size_t count, void* userdata) {
  TransferState* state = static_cast<TransferState*>(userdata);
  const size_t length = size * count;
  if (!PrepareDestinationOnFirstChunk(state)) {
    return 0;
  }
  if (state->ignore_body) {
    return length;
  }
  if (state->file >= 0) {
    size_t written = 0;
    while (written < length) {
      const ssize_t n = write(state->file, data + written, length - written);
      if (n <= 0) {
        state->disk_full = (errno == ENOSPC);
        state->write_failed = true;
        return 0;
      }
      written += static_cast<size_t>(n);
    }
  } else if (state->body != nullptr) {
    state->body->append(data, length);
  }
  state->transferred += static_cast<int64_t>(length);
  if (!ReportProgress(state->progress, state->base_offset + state->transferred,
                      state->total_size)) {
    state->cancelled = true;
    return 0;
  }
  return length;
}

int ProgressCallback(void* userdata, curl_off_t download_total, curl_off_t download_now,
                     curl_off_t, curl_off_t) {
  TransferState* state = static_cast<TransferState*>(userdata);
  if (state->ignore_body) {
    return 0;
  }
  const int64_t total =
      state->total_size > 0
          ? state->total_size
          : (download_total > 0 ? state->base_offset + static_cast<int64_t>(download_total) : 0);
  const int64_t received =
      state->base_offset +
      (state->transferred > 0 ? state->transferred
                              : (download_now > 0 ? static_cast<int64_t>(download_now) : 0));
  if (!ReportProgress(state->progress, received, total)) {
    state->cancelled = true;
    return 1;
  }
  return 0;
}

void EnsureCurlInitialized() {
  static const bool initialized = [] {
    return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
  }();
  (void)initialized;
}

class LinuxHttpImpl final : public HttpClient::Impl {
 public:
  HttpResult Get(const std::string& url, const std::string& destination_path,
                 const HttpProgress& progress, const HttpRequestOptions& options) override {
    HttpResult result;
    EnsureCurlInitialized();

    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
      result.error = "cannot start an HTTP transfer";
      result.error_code = "network";
      return result;
    }

    TransferState state;
    state.curl = curl;
    state.progress = &progress;
    state.destination_path = destination_path;
    state.resume_from = options.resume_from;
    std::string body;
    if (destination_path.empty()) {
      state.body = &body;
    }

    char error_buffer[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 3600L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "dazzle_updater");
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, HeaderCallback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &state);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &state);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, ProgressCallback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &state);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error_buffer);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 0L);

    struct curl_slist* header_list = nullptr;
    for (const HttpHeader& header : options.headers) {
      const std::string line = header.name + ": " + header.value;
      struct curl_slist* next = curl_slist_append(header_list, line.c_str());
      if (next == nullptr) {
        curl_slist_free_all(header_list);
        curl_easy_cleanup(curl);
        result.error = "cannot allocate HTTP request headers";
        result.error_code = "network";
        return result;
      }
      header_list = next;
    }
    if (header_list != nullptr) {
      curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
    }

    const CURLcode code = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(header_list);
    curl_easy_cleanup(curl);

    if (state.file >= 0) {
      close(state.file);
      state.file = -1;
    }

    // Handle an empty 200 OK file response where WriteCallback was never invoked.
    if (code == CURLE_OK && status == 200 && !destination_path.empty() && !state.file_opened &&
        !state.cancelled && !state.write_failed) {
      const int empty_fd = open(destination_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (empty_fd >= 0) {
        close(empty_fd);
        state.file_opened = true;
      } else {
        state.disk_full = (errno == ENOSPC);
        state.write_failed = true;
      }
    }

    const bool http_ok = status >= 200 && status < 300;
    const bool truncated = code == CURLE_PARTIAL_FILE ||
                           (http_ok && !state.cancelled && !state.write_failed &&
                            state.content_length > 0 && state.transferred < state.content_length);

    result.status_code = static_cast<int>(status);
    result.resumed = state.resumed;
    result.accept_ranges_bytes = state.accept_ranges_bytes || status == 206;
    result.etag = state.etag;
    result.last_modified = state.last_modified;
    result.content_range = state.content_range;
    result.content_length = state.content_length;
    result.total_size = state.total_size > 0 ? state.total_size : state.content_length;
    result.bytes_transferred = state.transferred;
    result.file_size = state.file_opened ? (state.base_offset + state.transferred) : 0;
    result.truncated_transfer = truncated;
    result.ok = code == CURLE_OK && http_ok && !truncated && !state.cancelled &&
                !state.write_failed && !state.invalid_range;

    if (state.cancelled) {
      result.error = "the transfer was cancelled";
      result.error_code = "cancelled";
    } else if (state.invalid_range) {
      result.error = "server returned HTTP 206 with an incompatible Content-Range";
      result.error_code = "network";
    } else if (state.disk_full) {
      result.error = "insufficient disk space while writing " + destination_path;
      result.error_code = "disk-space";
    } else if (state.write_failed) {
      result.error = "cannot write the download to " + destination_path;
      result.error_code = "permission";
    } else if (code != CURLE_OK) {
      const std::string detail =
          error_buffer[0] != '\0' ? std::string(error_buffer) : curl_easy_strerror(code);
      result.error = "the transfer failed: " + detail;
      result.error_code = "network";
    } else if (truncated) {
      result.error = "the transfer ended early";
      result.error_code = "network";
    } else if (!http_ok) {
      result.error = status != 0 ? "the server answered with HTTP " + std::to_string(status)
                                 : "the server did not answer";
      result.error_code = "network";
    }

    if (result.ok && state.body != nullptr) {
      result.body = std::move(body);
    }
    if (!result.ok && !destination_path.empty() && state.file_opened) {
      if (!options.preserve_partial_on_error || state.cancelled) {
        std::remove(destination_path.c_str());
        result.file_size = 0;
      }
    }
    return result;
  }
};

}  // namespace

bool HttpIsAvailable() {
  return true;
}

HttpClient::HttpClient() : pimpl_(std::make_unique<LinuxHttpImpl>()) {}

HttpClient::~HttpClient() = default;

}  // namespace dazzle_updater
