#include "release_index_source.h"

#include "foundation/http.h"
#include "release_index_parse.h"
#include "store_target.h"
#include "update_source.h"

#include <string>

namespace dazzle_updater {
namespace {

/// Trims leading and trailing ASCII spaces, returning empty if the trimmed string is empty.
std::string TrimSpaces(const std::string& value) {
  const size_t first = value.find_first_not_of(' ');
  if (first == std::string::npos) {
    return "";
  }
  const size_t last = value.find_last_not_of(' ');
  return value.substr(first, last - first + 1);
}

/// The UpdateSource the release index module registers as "release-index": fetch the
/// document, then let the parser pick the release.
class ReleaseIndexFinder final : public UpdateSource {
 public:
  bool FindUpdate(const UpdateQuery& query, Release* release, bool* found, std::string* error,
                  std::string* error_code) override {
    *found = false;
    auto& source = ReleaseIndexSource::GetInstance();
    const std::string base_url = source.GetUrl();
    const std::string accept_language = source.GetAcceptLanguage();
    if (base_url.empty()) {
      *error = "no release index url is set";
      *error_code = "invalid-index";
      return false;
    }
    const std::string channel = NormalizeChannel(query.channel);
    const std::string distribution = NormalizeDistribution(query.distribution);
    const std::string request_url = BuildReleaseIndexRequestUrl(
        base_url, channel, distribution, query.automatic_apple_store);
    if (request_url.empty()) {
      *error = "release index URL conflicts with the channel or verified Apple distribution";
      *error_code = "invalid-index";
      return false;
    }
    HttpRequestOptions options;
    if (!accept_language.empty()) {
      options.headers.push_back({"Accept-Language", accept_language});
    }
    const HttpResult response = HttpClient::GetInstance().Get(request_url, "", HttpProgress(), options);
    if (!response.ok) {
      *error = response.error;
      *error_code = response.error_code.empty() ? "network" : response.error_code;
      return false;
    }
    return ParseReleaseIndex(response.body, query, release, found, error, error_code);
  }
};

/// Registers the module during static initialization, so Updater::SetSource() can name it.
struct ReleaseIndexSourceRegistration {
  ReleaseIndexSourceRegistration() {
    static ReleaseIndexFinder finder;
    RegisterUpdateSource("release-index", &finder);
  }
};

const ReleaseIndexSourceRegistration kRegistration;

}  // namespace

ReleaseIndexSource& ReleaseIndexSource::GetInstance() {
  static ReleaseIndexSource instance;
  return instance;
}

ReleaseIndexSource::ReleaseIndexSource() = default;

ReleaseIndexSource::~ReleaseIndexSource() = default;

void ReleaseIndexSource::SetUrl(const std::string& url) {
  std::lock_guard<std::mutex> lock(mutex_);
  url_ = url;
}

std::string ReleaseIndexSource::GetUrl() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return url_;
}

void ReleaseIndexSource::SetAcceptLanguage(const std::string& accept_language) {
  if (accept_language.empty()) {
    std::lock_guard<std::mutex> lock(mutex_);
    accept_language_.clear();
    return;
  }
  if (!IsValidHttpHeaderValue(accept_language)) {
    return;
  }
  const std::string trimmed = TrimSpaces(accept_language);
  std::lock_guard<std::mutex> lock(mutex_);
  accept_language_ = trimmed;
}

std::string ReleaseIndexSource::GetAcceptLanguage() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return accept_language_;
}

}  // namespace dazzle_updater
