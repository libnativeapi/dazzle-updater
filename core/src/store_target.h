#pragma once

#include <functional>
#include <string>

// Internal channel, distribution, release index query URL, and store target validation /
// resolution helpers. Not listed in API_HEADERS, so codegen ignores it and it reaches no
// binding.

namespace dazzle_updater {

/// Normalized ASCII lowercase copy of `value`.
std::string ToLowerAscii(const std::string& value);

/// Returns `value` lowercased, or "stable" when empty.
std::string NormalizeChannel(const std::string& value);

/// Returns `value` lowercased, or "standalone" when empty.
std::string NormalizeDistribution(const std::string& value);

/// True for "stable", "beta" or "dev" (already normalized).
bool IsValidChannel(const std::string& channel);

/// True for "standalone", "appstore", "msstore" or "testflight" (already normalized).
bool IsValidDistribution(const std::string& distribution);

/// True for "appstore", "msstore" or "testflight" (already normalized).
bool IsStoreDistribution(const std::string& distribution);

/// Appends `channel` and `distribution` query parameters to `base_url` unless already
/// present in its query string. Automatic Apple mode rejects conflicting preconfigured
/// values (empty result) so the endpoint cannot silently select the wrong storefront.
std::string BuildReleaseIndexRequestUrl(const std::string& base_url, const std::string& channel,
                                        const std::string& distribution,
                                        bool automatic_apple_store = false);

/// Resolved and validated store destination for one store update.
struct StoreTarget {
  bool valid = false;
  std::string native_url;    ///< Native store URI to try first; empty when none applies.
  std::string fallback_url;  ///< Official HTTPS fallback URL; empty when none applies.
  std::string display_url;   ///< Canonical URL reported by Updater::GetUpdateStoreUrl().
  std::string error;         ///< English reason when `valid` is false.
};

/// Resolves and validates a store target for `distribution` ("appstore", "msstore" or
/// "testflight") on `platform`.
///
/// Host-configured values take strict precedence over release-index values:
/// 1. `host_app_id` (if non-empty; if invalid, fails rather than falling back to index)
/// 2. `host_url` (if non-empty; if invalid, fails rather than falling back to index)
/// 3. `release_app_id` / `release_url` from the release index
///
/// Rejects arbitrary schemes, untrusted domains, userinfo, whitespace/control characters,
/// path traversal and cross-store URLs.
StoreTarget ResolveStoreTarget(const std::string& distribution, const std::string& platform,
                               const std::string& host_app_id, const std::string& host_url,
                               const std::string& release_app_id, const std::string& release_url);

/// Internal opener signature used by unit tests to intercept external URL launches.
using ExternalUrlOpener = std::function<bool(const std::string& url, std::string* error,
                                             std::string* error_code)>;

/// Installs or clears (empty function) an override for OpenStoreTargetUrl() in tests.
void SetExternalUrlOpenerForTesting(ExternalUrlOpener opener);

/// Opens one validated store or HTTPS URL via the platform seam (or the testing override).
bool OpenStoreTargetUrl(const std::string& url, std::string* error, std::string* error_code);

}  // namespace dazzle_updater
