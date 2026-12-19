#include "http.h"

#include <cctype>
#include <cstring>
#include <string>

namespace dazzle_updater {
namespace {

bool StartsWithScheme(const std::string& url, const char* scheme) {
  const size_t length = std::strlen(scheme);
  if (url.size() <= length) {
    return false;
  }
  for (size_t i = 0; i < length; ++i) {
    if (std::tolower(static_cast<unsigned char>(url[i])) != scheme[i]) {
      return false;
    }
  }
  return true;
}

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

bool IsTokenChar(unsigned char ch) {
  if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) {
    return true;
  }
  switch (ch) {
    case '!':
    case '#':
    case '$':
    case '%':
    case '&':
    case '\'':
    case '*':
    case '+':
    case '-':
    case '.':
    case '^':
    case '_':
    case '`':
    case '|':
    case '~':
      return true;
    default:
      return false;
  }
}

}  // namespace

bool IsHttpUrl(const std::string& url) {
  const char* scheme = nullptr;
  if (StartsWithScheme(url, "https://")) {
    scheme = "https://";
  } else if (StartsWithScheme(url, "http://")) {
    scheme = "http://";
  } else {
    return false;
  }
  const std::string rest = url.substr(std::strlen(scheme));
  const size_t authority_end = rest.find_first_of("/?#");
  return !rest.substr(0, authority_end).empty();
}

bool IsValidHttpHeaderName(const std::string& name) {
  if (name.empty()) {
    return false;
  }
  for (unsigned char ch : name) {
    if (!IsTokenChar(ch)) {
      return false;
    }
  }
  return true;
}

bool IsValidHttpHeaderValue(const std::string& value) {
  if (value.empty()) {
    return false;
  }
  bool has_visible = false;
  for (unsigned char ch : value) {
    // Reject CR, LF, NUL, tabs, other ASCII control characters, DEL, and non-ASCII bytes.
    if (ch < 0x20 || ch >= 0x7f) {
      return false;
    }
    if (ch != ' ') {
      has_visible = true;
    }
  }
  return has_visible;
}

HttpClient& HttpClient::GetInstance() {
  static HttpClient instance;
  return instance;
}

HttpResult HttpClient::Get(const std::string& url, const std::string& destination_path,
                           const HttpProgress& progress, const HttpRequestOptions& options) {
  if (!IsHttpUrl(url)) {
    HttpResult result;
    result.error = "the address is not an HTTP or HTTPS URL";
    result.error_code = "network";
    return result;
  }
  HttpRequestOptions normalized;
  normalized.resume_from = (!destination_path.empty() && options.resume_from > 0)
                               ? options.resume_from
                               : 0;
  normalized.if_range = normalized.resume_from > 0 ? options.if_range : std::string();
  normalized.preserve_partial_on_error = options.preserve_partial_on_error;

  auto upsert_header = [&normalized](const std::string& name, const std::string& value) {
    for (HttpHeader& existing : normalized.headers) {
      if (EqualsIgnoreCase(existing.name, name)) {
        existing.name = name;
        existing.value = value;
        return;
      }
    }
    normalized.headers.push_back(HttpHeader{name, value});
  };

  for (const HttpHeader& header : options.headers) {
    if (!IsValidHttpHeaderName(header.name) || !IsValidHttpHeaderValue(header.value)) {
      HttpResult result;
      result.error = "invalid HTTP request header";
      result.error_code = "network";
      return result;
    }
    upsert_header(header.name, header.value);
  }
  if (normalized.resume_from > 0) {
    upsert_header("Range", "bytes=" + std::to_string(normalized.resume_from) + "-");
    if (!normalized.if_range.empty() && IsValidHttpHeaderValue(normalized.if_range)) {
      upsert_header("If-Range", normalized.if_range);
    }
  }
  if (!pimpl_) {
    HttpResult result;
    result.error = "the platform HTTP stack is not available";
    result.error_code = "unsupported-platform";
    return result;
  }
  return pimpl_->Get(url, destination_path, progress, normalized);
}

namespace {

std::string TrimAscii(const std::string& text) {
  size_t begin = 0;
  while (begin < text.size() && (text[begin] == ' ' || text[begin] == '\t')) {
    ++begin;
  }
  size_t end = text.size();
  while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) {
    --end;
  }
  return text.substr(begin, end - begin);
}

bool ParseNonNegativeInt64(const std::string& text, int64_t* out) {
  if (text.empty()) {
    return false;
  }
  int64_t value = 0;
  for (char ch : text) {
    if (ch < '0' || ch > '9') {
      return false;
    }
    const int digit = ch - '0';
    if (value > (INT64_MAX - digit) / 10) {
      return false;
    }
    value = value * 10 + digit;
  }
  *out = value;
  return true;
}

}  // namespace

bool ParseContentRange(const std::string& header, int64_t* start, int64_t* end, int64_t* total) {
  const std::string trimmed = TrimAscii(header);
  if (trimmed.size() < 7) {
    return false;
  }
  const std::string prefix = trimmed.substr(0, 6);
  if (!EqualsIgnoreCase(prefix, "bytes ")) {
    return false;
  }
  const std::string spec = TrimAscii(trimmed.substr(6));
  const size_t slash = spec.find('/');
  if (slash == std::string::npos) {
    return false;
  }
  const std::string range_part = TrimAscii(spec.substr(0, slash));
  const std::string total_part = TrimAscii(spec.substr(slash + 1));
  const size_t dash = range_part.find('-');
  if (dash == std::string::npos) {
    return false;
  }
  int64_t parsed_start = 0;
  int64_t parsed_end = 0;
  int64_t parsed_total = 0;
  if (!ParseNonNegativeInt64(range_part.substr(0, dash), &parsed_start) ||
      !ParseNonNegativeInt64(range_part.substr(dash + 1), &parsed_end)) {
    return false;
  }
  if (parsed_end < parsed_start) {
    return false;
  }
  if (total_part != "*") {
    if (!ParseNonNegativeInt64(total_part, &parsed_total) || parsed_total <= parsed_end) {
      return false;
    }
  }
  if (start != nullptr) {
    *start = parsed_start;
  }
  if (end != nullptr) {
    *end = parsed_end;
  }
  if (total != nullptr) {
    *total = parsed_total;
  }
  return true;
}

bool AcceptRangesHasBytes(const std::string& header) {
  size_t pos = 0;
  while (pos <= header.size()) {
    const size_t comma = header.find(',', pos);
    const std::string token =
        TrimAscii(comma == std::string::npos ? header.substr(pos) : header.substr(pos, comma - pos));
    if (EqualsIgnoreCase(token, "bytes")) {
      return true;
    }
    if (comma == std::string::npos) {
      break;
    }
    pos = comma + 1;
  }
  return false;
}

bool IsStrongETag(const std::string& etag) {
  const std::string trimmed = TrimAscii(etag);
  return trimmed.size() >= 2 && trimmed.front() == '"' && trimmed.back() == '"';
}

}  // namespace dazzle_updater
