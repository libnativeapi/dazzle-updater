#include "store_target.h"

#include "foundation/system.h"

#include <cctype>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace dazzle_updater {
namespace {

std::mutex& OpenerMutex() {
  static std::mutex mutex;
  return mutex;
}

ExternalUrlOpener& TestingOpener() {
  static ExternalUrlOpener opener;
  return opener;
}

bool HasControlOrWhitespace(const std::string& value) {
  for (unsigned char ch : value) {
    if (ch <= 0x20 || ch >= 0x7f) {
      return true;
    }
  }
  return false;
}

bool HasPathTraversal(const std::string& path) {
  size_t pos = 0;
  while (pos < path.size()) {
    const size_t slash = path.find('/', pos);
    const std::string segment =
        slash == std::string::npos ? path.substr(pos) : path.substr(pos, slash - pos);
    if (segment == "..") {
      return true;
    }
    if (slash == std::string::npos) {
      break;
    }
    pos = slash + 1;
  }
  return false;
}

bool IsDigits(const std::string& value) {
  if (value.empty()) {
    return false;
  }
  for (unsigned char ch : value) {
    if (!std::isdigit(ch)) {
      return false;
    }
  }
  return true;
}

bool IsAlphaNumeric(const std::string& value) {
  if (value.empty()) {
    return false;
  }
  for (unsigned char ch : value) {
    if (!std::isalnum(ch)) {
      return false;
    }
  }
  return true;
}

bool IsTestFlightCode(const std::string& value) {
  if (value.size() < 4 || value.size() > 64) {
    return false;
  }
  for (unsigned char ch : value) {
    if (!std::isalnum(ch) && ch != '-' && ch != '_') {
      return false;
    }
  }
  return true;
}

struct ParsedUrl {
  std::string scheme;          // lowercase
  std::string host;            // lowercase
  std::string path_and_query;  // includes leading '/' when non-empty
  std::string path;
  std::string query;
};

bool ParseStrictUrl(const std::string& raw, ParsedUrl* out) {
  if (raw.empty() || HasControlOrWhitespace(raw)) {
    return false;
  }
  const size_t scheme_end = raw.find("://");
  if (scheme_end == std::string::npos || scheme_end == 0) {
    return false;
  }
  out->scheme = ToLowerAscii(raw.substr(0, scheme_end));
  const size_t authority_start = scheme_end + 3;
  const size_t path_start = raw.find_first_of("/?#", authority_start);
  const std::string authority =
      path_start == std::string::npos ? raw.substr(authority_start)
                                      : raw.substr(authority_start, path_start - authority_start);
  // Reject empty host, userinfo (@), or port (:) in store URLs.
  if (authority.empty() || authority.find('@') != std::string::npos ||
      authority.find(':') != std::string::npos) {
    return false;
  }
  out->host = ToLowerAscii(authority);

  const std::string tail = path_start == std::string::npos ? std::string() : raw.substr(path_start);
  const size_t hash = tail.find('#');
  out->path_and_query = hash == std::string::npos ? tail : tail.substr(0, hash);
  const size_t q = out->path_and_query.find('?');
  if (q == std::string::npos) {
    out->path = out->path_and_query;
    out->query.clear();
  } else {
    out->path = out->path_and_query.substr(0, q);
    out->query = out->path_and_query.substr(q + 1);
  }
  if (!out->path.empty() && HasPathTraversal(out->path)) {
    return false;
  }
  return true;
}

enum class QueryMatch { kMissing, kMatches, kConflicts };

QueryMatch MatchQuery(const std::string& query, const std::string& key, const std::string& value) {
  bool found = false;
  size_t pos = 0;
  while (pos < query.size()) {
    const size_t amp = query.find('&', pos);
    const std::string pair =
        amp == std::string::npos ? query.substr(pos) : query.substr(pos, amp - pos);
    const size_t eq = pair.find('=');
    const std::string name = eq == std::string::npos ? pair : pair.substr(0, eq);
    if (name == key) {
      if (eq == std::string::npos || pair.substr(eq + 1) != value) {
        return QueryMatch::kConflicts;
      }
      found = true;
    }
    if (amp == std::string::npos) {
      break;
    }
    pos = amp + 1;
  }
  return found ? QueryMatch::kMatches : QueryMatch::kMissing;
}

std::string ExtractQueryValueCaseInsensitive(const std::string& query, const std::string& key) {
  const std::string lower_key = ToLowerAscii(key);
  size_t pos = 0;
  while (pos < query.size()) {
    const size_t amp = query.find('&', pos);
    const std::string pair =
        amp == std::string::npos ? query.substr(pos) : query.substr(pos, amp - pos);
    const size_t eq = pair.find('=');
    if (eq != std::string::npos) {
      const std::string name = ToLowerAscii(pair.substr(0, eq));
      if (name == lower_key) {
        return pair.substr(eq + 1);
      }
    }
    if (amp == std::string::npos) {
      break;
    }
    pos = amp + 1;
  }
  return "";
}

std::string ExtractMsStoreProductIdFromPath(const std::string& path) {
  // Common Microsoft Store URLs end with the 12-character product ID:
  // /detail/9NBLGGH4NNS1, /store/detail/app-name/9NBLGGH4NNS1, /p/app-name/9NBLGGH4NNS1
  size_t end = path.size();
  while (end > 0 && path[end - 1] == '/') {
    --end;
  }
  if (end == 0) {
    return "";
  }
  const size_t slash = path.find_last_of('/', end - 1);
  const std::string last =
      slash == std::string::npos ? path.substr(0, end) : path.substr(slash + 1, end - slash - 1);
  if (last.size() >= 8 && last.size() <= 20 && IsAlphaNumeric(last)) {
    return last;
  }
  return "";
}

bool ResolveFromAppId(const std::string& distribution, const std::string& platform,
                      const std::string& app_id, StoreTarget* target) {
  if (app_id.empty() || HasControlOrWhitespace(app_id)) {
    return false;
  }
  if (distribution == "appstore") {
    std::string digits = app_id;
    if (digits.size() > 2 &&
        (digits[0] == 'i' || digits[0] == 'I') &&
        (digits[1] == 'd' || digits[1] == 'D')) {
      digits = digits.substr(2);
    }
    if (digits.empty() || digits.size() > 20 || !IsDigits(digits)) {
      return false;
    }
    target->valid = true;
    target->fallback_url = "https://apps.apple.com/app/id" + digits;
    if (platform == "macos") {
      target->native_url = "macappstore://apps.apple.com/app/id" + digits;
    } else if (platform == "ios") {
      target->native_url = "itms-apps://apps.apple.com/app/id" + digits;
    }
    target->display_url = target->fallback_url;
    return true;
  }
  if (distribution == "msstore") {
    if (app_id.size() < 8 || app_id.size() > 20 || !IsAlphaNumeric(app_id)) {
      return false;
    }
    target->valid = true;
    target->fallback_url = "https://apps.microsoft.com/detail/" + app_id;
    if (platform == "windows") {
      target->native_url = "ms-windows-store://pdp/?productid=" + app_id;
    }
    target->display_url = target->fallback_url;
    return true;
  }
  if (distribution == "testflight") {
    if (!IsTestFlightCode(app_id)) {
      return false;
    }
    target->valid = true;
    target->fallback_url = "https://testflight.apple.com/join/" + app_id;
    if (platform == "macos" || platform == "ios") {
      target->native_url = "itms-beta://testflight.apple.com/join/" + app_id;
    }
    target->display_url = target->fallback_url;
    return true;
  }
  return false;
}

bool ResolveFromUrl(const std::string& distribution, const std::string& platform,
                    const std::string& url, StoreTarget* target) {
  ParsedUrl parsed;
  if (!ParseStrictUrl(url, &parsed)) {
    return false;
  }
  if (distribution == "appstore") {
    const bool trusted_host =
        parsed.host == "apps.apple.com" || parsed.host == "itunes.apple.com";
    if (!trusted_host || parsed.path.size() <= 1 || parsed.path[0] != '/') {
      return false;
    }
    if (parsed.scheme == "https") {
      target->valid = true;
      target->fallback_url = url;
      if (platform == "macos") {
        target->native_url = "macappstore://" + parsed.host + parsed.path_and_query;
      } else if (platform == "ios") {
        target->native_url = "itms-apps://" + parsed.host + parsed.path_and_query;
      }
      target->display_url = target->fallback_url;
      return true;
    }
    if (parsed.scheme == "macappstore" || parsed.scheme == "itms-apps") {
      target->valid = true;
      target->fallback_url = "https://" + parsed.host + parsed.path_and_query;
      if (platform == "macos" || platform == "ios") {
        target->native_url = url;
      }
      target->display_url = target->fallback_url;
      return true;
    }
    return false;
  }
  if (distribution == "msstore") {
    if (parsed.scheme == "https") {
      const bool trusted_host = parsed.host == "apps.microsoft.com" ||
                                parsed.host == "www.microsoft.com" ||
                                parsed.host == "microsoft.com" ||
                                parsed.host == "get.microsoft.com";
      if (!trusted_host || parsed.path.size() <= 1 || parsed.path[0] != '/') {
        return false;
      }
      target->valid = true;
      target->fallback_url = url;
      const std::string id = ExtractMsStoreProductIdFromPath(parsed.path);
      if (!id.empty() && platform == "windows") {
        target->native_url = "ms-windows-store://pdp/?productid=" + id;
      }
      target->display_url = target->fallback_url;
      return true;
    }
    if (parsed.scheme == "ms-windows-store") {
      if (parsed.host != "pdp") {
        return false;
      }
      const std::string product_id = ExtractQueryValueCaseInsensitive(parsed.query, "productid");
      const std::string pfm = ExtractQueryValueCaseInsensitive(parsed.query, "pfm");
      if (!product_id.empty() && product_id.size() >= 8 && product_id.size() <= 20 &&
          IsAlphaNumeric(product_id)) {
        target->valid = true;
        target->fallback_url = "https://apps.microsoft.com/detail/" + product_id;
        if (platform == "windows") {
          target->native_url = url;
        }
        target->display_url = target->fallback_url;
        return true;
      }
      if (!pfm.empty()) {
        target->valid = true;
        if (platform == "windows") {
          target->native_url = url;
        }
        target->display_url = url;
        return true;
      }
      return false;
    }
    return false;
  }
  if (distribution == "testflight") {
    const bool trusted_host =
        parsed.host == "testflight.apple.com" || parsed.host == "beta.itunes.apple.com";
    if (!trusted_host || parsed.path.size() <= 1 || parsed.path[0] != '/') {
      return false;
    }
    if (parsed.scheme == "https") {
      target->valid = true;
      target->fallback_url = url;
      if (platform == "macos" || platform == "ios") {
        target->native_url = "itms-beta://" + parsed.host + parsed.path_and_query;
      }
      target->display_url = target->fallback_url;
      return true;
    }
    if (parsed.scheme == "itms-beta") {
      target->valid = true;
      target->fallback_url = "https://" + parsed.host + parsed.path_and_query;
      if (platform == "macos" || platform == "ios") {
        target->native_url = url;
      }
      target->display_url = target->fallback_url;
      return true;
    }
    return false;
  }
  return false;
}

}  // namespace

std::string ToLowerAscii(const std::string& value) {
  std::string lowered = value;
  for (char& ch : lowered) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return lowered;
}

std::string NormalizeChannel(const std::string& value) {
  return value.empty() ? std::string("stable") : ToLowerAscii(value);
}

std::string NormalizeDistribution(const std::string& value) {
  return value.empty() ? std::string("standalone") : ToLowerAscii(value);
}

bool IsValidChannel(const std::string& channel) {
  return channel == "stable" || channel == "beta" || channel == "dev";
}

bool IsValidDistribution(const std::string& distribution) {
  return distribution == "standalone" || distribution == "appstore" ||
         distribution == "msstore" || distribution == "testflight";
}

bool IsStoreDistribution(const std::string& distribution) {
  return distribution == "appstore" || distribution == "msstore" || distribution == "testflight";
}

std::string BuildReleaseIndexRequestUrl(const std::string& base_url, const std::string& channel,
                                        const std::string& distribution,
                                        bool automatic_apple_store) {
  if (base_url.empty()) {
    return base_url;
  }
  const size_t hash = base_url.find('#');
  const std::string before_hash = hash == std::string::npos ? base_url : base_url.substr(0, hash);
  const std::string fragment = hash == std::string::npos ? std::string() : base_url.substr(hash);

  const size_t q = before_hash.find('?');
  const std::string existing_query =
      q == std::string::npos ? std::string() : before_hash.substr(q + 1);

  const auto channel_match = MatchQuery(existing_query, "channel", channel);
  const auto distribution_match = MatchQuery(existing_query, "distribution", distribution);
  if (automatic_apple_store && (channel_match == QueryMatch::kConflicts ||
                                distribution_match == QueryMatch::kConflicts)) {
    return "";
  }
  std::vector<std::string> to_add;
  if (!channel.empty() && channel_match == QueryMatch::kMissing) {
    to_add.push_back("channel=" + channel);
  }
  if (!distribution.empty() && distribution_match == QueryMatch::kMissing) {
    to_add.push_back("distribution=" + distribution);
  }
  if (to_add.empty()) {
    return base_url;
  }

  std::string result = before_hash;
  if (q == std::string::npos) {
    result.push_back('?');
  } else if (!existing_query.empty() && result.back() != '&' && result.back() != '?') {
    result.push_back('&');
  }
  for (size_t i = 0; i < to_add.size(); ++i) {
    if (i > 0) {
      result.push_back('&');
    }
    result += to_add[i];
  }
  result += fragment;
  return result;
}

StoreTarget ResolveStoreTarget(const std::string& distribution, const std::string& platform,
                               const std::string& host_app_id, const std::string& host_url,
                               const std::string& release_app_id, const std::string& release_url) {
  StoreTarget target;
  if (!IsStoreDistribution(distribution)) {
    target.error = "distribution \"" + distribution + "\" does not use a store target";
    return target;
  }

  // Host configuration takes strict precedence; an invalid host target must not fall back
  // to an index-provided target.
  if (!host_app_id.empty()) {
    if (ResolveFromAppId(distribution, platform, host_app_id, &target)) {
      return target;
    }
    target.error = "configured store app id is invalid for " + distribution;
    return target;
  }
  if (!host_url.empty()) {
    if (ResolveFromUrl(distribution, platform, host_url, &target)) {
      return target;
    }
    target.error = "configured store url is invalid or untrusted for " + distribution;
    return target;
  }

  // No host target: fall back to a trusted target offered by the release index.
  if (!release_app_id.empty()) {
    if (ResolveFromAppId(distribution, platform, release_app_id, &target)) {
      return target;
    }
    if (!release_url.empty() && ResolveFromUrl(distribution, platform, release_url, &target)) {
      return target;
    }
    target.error = "release store app id is invalid for " + distribution;
    return target;
  }
  if (!release_url.empty()) {
    if (ResolveFromUrl(distribution, platform, release_url, &target)) {
      return target;
    }
    target.error = "release store url is invalid or untrusted for " + distribution;
    return target;
  }

  target.error = "no store target is configured for " + distribution;
  return target;
}

void SetExternalUrlOpenerForTesting(ExternalUrlOpener opener) {
  std::lock_guard<std::mutex> lock(OpenerMutex());
  TestingOpener() = std::move(opener);
}

bool OpenStoreTargetUrl(const std::string& url, std::string* error, std::string* error_code) {
  ExternalUrlOpener opener;
  {
    std::lock_guard<std::mutex> lock(OpenerMutex());
    opener = TestingOpener();
  }
  if (opener) {
    return opener(url, error, error_code);
  }
  return OpenExternalUrl(url, error, error_code);
}

}  // namespace dazzle_updater
