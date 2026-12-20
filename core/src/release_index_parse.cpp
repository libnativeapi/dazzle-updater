#include "release_index_parse.h"

#include "store_target.h"
#include "version.h"

#include "../third_party/nlohmann/json.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dazzle_updater {
namespace {

constexpr int kSchema = 1;
constexpr const char* kUniversalArch = "universal";

// Reuse Version's zero-padding and overflow checks, but accept only decimal segments.
// A missing build is distinct from build zero.
std::optional<Version> NumericBuild(const std::string& version) {
  const size_t plus = version.find('+');
  if (plus == std::string::npos) {
    return std::nullopt;
  }
  const size_t end = version.find_last_not_of(" \t\n\r\f\v");
  const std::string build = version.substr(plus + 1, end - plus);
  Version parsed;
  if (build.find_first_not_of("0123456789.") != std::string::npos ||
      !Version::Parse(build, &parsed)) {
    return std::nullopt;
  }
  return parsed;
}

/// Reads a required, non-empty string field.
bool RequiredString(const nlohmann::json& object, const char* key, std::string* value) {
  const auto found = object.find(key);
  if (found == object.end() || !found->is_string()) {
    return false;
  }
  *value = found->get<std::string>();
  return !value->empty();
}

/// Reads an optional string field; a missing field or another type leaves `value` alone.
void OptionalString(const nlohmann::json& object, const char* key, std::string* value) {
  const auto found = object.find(key);
  if (found != object.end() && found->is_string()) {
    *value = found->get<std::string>();
  }
}

/// Reads an optional positive integer field; anything else leaves `value` alone.
void OptionalSize(const nlohmann::json& object, const char* key, int64_t* value) {
  const auto found = object.find(key);
  if (found == object.end()) {
    return;
  }
  if (found->is_number_unsigned()) {
    const uint64_t size = found->get<uint64_t>();
    if (size > 0 && size <= static_cast<uint64_t>(INT64_MAX)) {
      *value = static_cast<int64_t>(size);
    }
  } else if (found->is_number_integer()) {
    const int64_t size = found->get<int64_t>();
    if (size > 0) {
      *value = size;
    }
  }
}

/// Reads an integer field; anything else leaves `value` alone.
void OptionalInteger(const nlohmann::json& object, const char* key, int64_t* value) {
  const auto found = object.find(key);
  if (found == object.end() || !found->is_number_integer()) {
    return;
  }
  *value = found->is_number_unsigned() ? static_cast<int64_t>(found->get<uint64_t>())
                                       : found->get<int64_t>();
}

/// Whether the machine satisfies `minimum_system_version`. An unknown machine version
/// cannot be held back by a minimum.
bool MeetsMinimumSystemVersion(const std::string& minimum_system_version,
                               const std::string& system_version) {
  if (minimum_system_version.empty() || system_version.empty()) {
    return true;
  }
  Version minimum;
  Version system;
  if (Version::Parse(minimum_system_version, &minimum) && Version::Parse(system_version, &system) &&
      system.CompareTo(minimum) < 0) {
    return false;
  }
  return true;
}

/// Whether optional `platform` / `platforms` / `arch` / `minimumSystemVersion` filters on
/// a release or distribution entry match `query`.
bool EntryPlatformApplies(const nlohmann::json& object, const UpdateQuery& query,
                          bool* exact_arch) {
  *exact_arch = false;
  const auto platform_it = object.find("platform");
  const auto platforms_it = object.find("platforms");
  if (platform_it != object.end()) {
    if (!platform_it->is_string() || platform_it->get<std::string>() != query.platform) {
      return false;
    }
  } else if (platforms_it != object.end()) {
    if (!platforms_it->is_array()) {
      return false;
    }
    bool matched = false;
    for (const nlohmann::json& item : *platforms_it) {
      if (item.is_string() && item.get<std::string>() == query.platform) {
        matched = true;
        break;
      }
    }
    if (!matched) {
      return false;
    }
  }

  std::string arch = kUniversalArch;
  const auto arch_it = object.find("arch");
  if (arch_it != object.end()) {
    if (!arch_it->is_string() || arch_it->get<std::string>().empty()) {
      return false;
    }
    arch = arch_it->get<std::string>();
  }
  if (arch == query.arch) {
    *exact_arch = true;
  } else if (arch == kUniversalArch) {
    *exact_arch = false;
  } else {
    return false;
  }

  std::string minimum_system_version;
  OptionalString(object, "minimumSystemVersion", &minimum_system_version);
  return MeetsMinimumSystemVersion(minimum_system_version, query.system_version);
}

/// One `assets` entry, as far as dazzle_updater reads it.
struct Asset {
  std::string platform;
  std::string arch;
  std::string minimum_system_version;
  std::string url;
  std::string format;
  std::string signature;
  std::string installer_arguments;
  int64_t size = 0;
};

/// Reads an asset. False when a required field is missing or of the wrong type, in which
/// case the asset is skipped.
bool ParseAsset(const nlohmann::json& object, Asset* asset) {
  if (!object.is_object()) {
    return false;
  }
  if (!RequiredString(object, "platform", &asset->platform) ||
      !RequiredString(object, "url", &asset->url) ||
      !RequiredString(object, "format", &asset->format) ||
      !RequiredString(object, "signature", &asset->signature)) {
    return false;
  }
  asset->format = ToLowerAscii(asset->format);
  asset->arch = kUniversalArch;
  OptionalString(object, "arch", &asset->arch);
  OptionalString(object, "minimumSystemVersion", &asset->minimum_system_version);
  OptionalString(object, "installerArguments", &asset->installer_arguments);
  OptionalSize(object, "size", &asset->size);
  return true;
}

bool IsSupportedFormat(const std::string& format,
                       const std::vector<std::string>& supported_formats) {
  const std::string lowered = ToLowerAscii(format);
  for (const std::string& supported : supported_formats) {
    if (ToLowerAscii(supported) == lowered) {
      return true;
    }
  }
  return false;
}

void AppendUnique(std::vector<std::string>* values, const std::string& value) {
  if (std::find(values->begin(), values->end(), value) == values->end()) {
    values->push_back(value);
  }
}

std::string JoinList(const std::vector<std::string>& values, bool quoted) {
  std::string out;
  for (size_t i = 0; i < values.size(); ++i) {
    if (i > 0) {
      out += ", ";
    }
    if (quoted) {
      out.push_back('"');
      out += values[i];
      out.push_back('"');
    } else {
      out += values[i];
    }
  }
  return out;
}

/// Whether an asset runs on this machine. `exact_arch` distinguishes an exact
/// architecture match from a universal build, which loses a tie.
bool AssetApplies(const Asset& asset, const UpdateQuery& query, bool* exact_arch) {
  if (asset.platform != query.platform) {
    return false;
  }
  if (asset.arch == query.arch) {
    *exact_arch = true;
  } else if (asset.arch == kUniversalArch) {
    *exact_arch = false;
  } else {
    return false;
  }
  return MeetsMinimumSystemVersion(asset.minimum_system_version, query.system_version);
}

struct DistributionMatch {
  bool matched = false;
  std::string store_app_id;
  std::string store_url;
};

/// Resolves whether `entry` matches `query_distribution` on `query`'s platform.
DistributionMatch MatchDistribution(const nlohmann::json& entry, const std::string& root_distribution,
                                    const std::string& query_distribution,
                                    const UpdateQuery& query) {
  DistributionMatch result;
  std::string release_store_app_id;
  std::string release_store_url;
  OptionalString(entry, "storeAppId", &release_store_app_id);
  OptionalString(entry, "storeUrl", &release_store_url);

  const auto distributions_it = entry.find("distributions");
  if (distributions_it != entry.end()) {
    if (!distributions_it->is_array()) {
      return result;
    }
    bool best_exact = false;
    for (const nlohmann::json& item : *distributions_it) {
      if (item.is_string()) {
        const std::string dist = ToLowerAscii(item.get<std::string>());
        if (dist != query_distribution) {
          continue;
        }
        bool exact = false;
        if (IsStoreDistribution(dist) && !EntryPlatformApplies(entry, query, &exact)) {
          continue;
        }
        if (!result.matched || (exact && !best_exact)) {
          result.matched = true;
          best_exact = exact;
          result.store_app_id = release_store_app_id;
          result.store_url = release_store_url;
        }
      } else if (item.is_object()) {
        std::string dist;
        if (!RequiredString(item, "distribution", &dist)) {
          continue;
        }
        dist = ToLowerAscii(dist);
        if (dist != query_distribution) {
          continue;
        }
        bool exact = false;
        if (!EntryPlatformApplies(item, query, &exact)) {
          continue;
        }
        if (!result.matched || (exact && !best_exact)) {
          result.matched = true;
          best_exact = exact;
          result.store_app_id = release_store_app_id;
          result.store_url = release_store_url;
          OptionalString(item, "storeAppId", &result.store_app_id);
          OptionalString(item, "storeUrl", &result.store_url);
        }
      }
    }
    return result;
  }

  std::string entry_distribution = root_distribution;
  const auto dist_it = entry.find("distribution");
  if (dist_it != entry.end()) {
    if (!dist_it->is_string()) {
      return result;
    }
    entry_distribution = ToLowerAscii(dist_it->get<std::string>());
  }
  if (!IsValidDistribution(entry_distribution) || entry_distribution != query_distribution) {
    return result;
  }
  if (IsStoreDistribution(entry_distribution)) {
    bool exact = false;
    if (!EntryPlatformApplies(entry, query, &exact)) {
      return result;
    }
  }
  result.matched = true;
  result.store_app_id = release_store_app_id;
  result.store_url = release_store_url;
  return result;
}

}  // namespace

bool ParseReleaseIndex(const std::string& document, const UpdateQuery& query, Release* release,
                       bool* found, std::string* error, std::string* error_code) {
  *found = false;
  const std::string query_channel = NormalizeChannel(query.channel);
  if (!IsValidChannel(query_channel)) {
    *error = "the channel \"" + query.channel + "\" is not supported";
    *error_code = "invalid-channel";
    return false;
  }
  const std::string query_distribution = NormalizeDistribution(query.distribution);
  if (!IsValidDistribution(query_distribution)) {
    *error = "the distribution \"" + query.distribution + "\" is not supported";
    *error_code = "invalid-distribution";
    return false;
  }

  const nlohmann::json root = nlohmann::json::parse(document, nullptr, false);
  if (root.is_discarded() || !root.is_object()) {
    *error = "the release index is not a JSON object";
    *error_code = "invalid-index";
    return false;
  }
  int64_t schema = -1;
  OptionalInteger(root, "schema", &schema);
  if (schema != kSchema) {
    *error = "unsupported release index schema";
    *error_code = "invalid-index";
    return false;
  }

  Version current;
  if (!Version::Parse(query.current_version, &current)) {
    *error = "the current version \"" + query.current_version + "\" is not a valid version";
    *error_code = "invalid-version";
    return false;
  }
  const auto releases = root.find("releases");
  if (releases == root.end() || !releases->is_array()) {
    *error = "the release index has no releases array";
    *error_code = "invalid-index";
    return false;
  }

  // Legacy documents without channel or distribution default to stable + standalone.
  std::string root_channel = "stable";
  if (const auto root_ch_it = root.find("channel"); root_ch_it != root.end()) {
    root_channel = root_ch_it->is_string() ? ToLowerAscii(root_ch_it->get<std::string>()) : "";
  }
  std::string root_distribution = "standalone";
  if (const auto root_dist_it = root.find("distribution"); root_dist_it != root.end()) {
    root_distribution =
        root_dist_it->is_string() ? ToLowerAscii(root_dist_it->get<std::string>()) : "";
  }

  const bool compare_builds = query_distribution == "testflight" && query.compare_testflight_builds;
  const auto current_build = compare_builds ? NumericBuild(query.current_version) : std::nullopt;
  std::optional<Version> best_build;
  bool have_best = false;
  Version best_version;
  Release best;
  std::vector<std::string> unsupported_formats;
  for (const nlohmann::json& entry : *releases) {
    if (!entry.is_object()) {
      continue;
    }
    Release candidate;
    if (!RequiredString(entry, "version", &candidate.version)) {
      continue;
    }
    Version candidate_version;
    if (!Version::Parse(candidate.version, &candidate_version)) {
      continue;  // An invalid version cannot be compared, so the release is skipped.
    }
    const int vs_current = candidate_version.CompareTo(current);
    const auto build = compare_builds ? NumericBuild(candidate.version) : std::nullopt;
    if (vs_current < 0 || (vs_current == 0 &&
                           (!build || !current_build || build->CompareTo(*current_build) <= 0))) {
      continue;
    }

    // Channel intersection: never cross channels.
    std::string entry_channel = root_channel;
    const auto channel_it = entry.find("channel");
    if (channel_it != entry.end()) {
      if (!channel_it->is_string()) {
        continue;
      }
      entry_channel = ToLowerAscii(channel_it->get<std::string>());
    }
    if (!IsValidChannel(entry_channel) || entry_channel != query_channel) {
      continue;
    }

    // Distribution intersection: never switch distributions.
    const DistributionMatch dist_match =
        MatchDistribution(entry, root_distribution, query_distribution, query);
    if (!dist_match.matched) {
      continue;
    }

    const auto assets = entry.find("assets");
    if (query_distribution == "standalone") {
      if (assets == entry.end() || !assets->is_array()) {
        continue;
      }
      bool have_asset = false;
      bool asset_exact = false;
      Asset best_asset;
      for (const nlohmann::json& asset_json : *assets) {
        Asset asset;
        if (!ParseAsset(asset_json, &asset)) {
          continue;
        }
        bool exact = false;
        if (!AssetApplies(asset, query, &exact)) {
          continue;
        }
        if (!IsSupportedFormat(asset.format, query.supported_formats)) {
          AppendUnique(&unsupported_formats, asset.format);
          continue;
        }
        if (!have_asset || (exact && !asset_exact)) {
          have_asset = true;
          asset_exact = exact;
          best_asset = asset;
        }
      }
      if (!have_asset) {
        continue;
      }
      candidate.action = "install";
      candidate.download_url = best_asset.url;
      candidate.size = best_asset.size;
      candidate.signature = best_asset.signature;
      candidate.format = best_asset.format;
      candidate.installer_arguments = best_asset.installer_arguments;
    } else {
      // Store distribution: assets may be empty or omitted; standalone packages are never
      // selected for a store distribution even if present on the same release.
      if (assets != entry.end() && !assets->is_array()) {
        continue;
      }
      candidate.action = "open-store";
      candidate.store_app_id = dist_match.store_app_id;
      candidate.store_url = dist_match.store_url;
    }

    if (have_best) {
      // For a newer marketing version, prefer a known build over an unknown one.
      const int vs_best = candidate_version.CompareTo(best_version);
      if (vs_best < 0 || (vs_best == 0 &&
                          (!build || (best_build && build->CompareTo(*best_build) <= 0)))) {
        continue;
      }
    }

    candidate.channel = query_channel;
    candidate.distribution = query_distribution;
    candidate.display_version = candidate.version;
    OptionalString(entry, "displayVersion", &candidate.display_version);
    if (build && !candidate.display_version.empty() &&
        candidate.display_version.find('+') == std::string::npos) {
      candidate.display_version += candidate.version.substr(candidate.version.find('+'));
    }
    OptionalString(entry, "releaseNotes", &candidate.release_notes);
    OptionalString(entry, "releaseNotesUrl", &candidate.release_notes_url);

    best = candidate;
    best_version = candidate_version;
    best_build = build;
    have_best = true;
  }

  if (!have_best) {
    if (!unsupported_formats.empty()) {
      const std::string platform = query.platform.empty() ? "this platform" : query.platform;
      if (query.supported_formats.empty()) {
        *error = "no supported installer format for " + platform + " (found " +
                 JoinList(unsupported_formats, true) +
                 "; this platform installer supports no formats)";
      } else {
        *error = "no supported installer format for " + platform + " (found " +
                 JoinList(unsupported_formats, true) + "; supported: " +
                 JoinList(query.supported_formats, false) + ")";
      }
      *error_code = "unsupported-format";
      return false;
    }
    return true;  // Up to date.
  }
  *release = best;
  *found = true;
  return true;
}

}  // namespace dazzle_updater
