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
  for (const HttpHeader& header : options.headers) {
    if (!IsValidHttpHeaderName(header.name) || !IsValidHttpHeaderValue(header.value)) {
      HttpResult result;
      result.error = "invalid HTTP request header";
      result.error_code = "network";
      return result;
    }
    bool replaced = false;
    for (HttpHeader& existing : normalized.headers) {
      if (EqualsIgnoreCase(existing.name, header.name)) {
        existing.name = header.name;
        existing.value = header.value;
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      normalized.headers.push_back(header);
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

}  // namespace dazzle_updater
