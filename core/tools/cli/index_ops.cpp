#include "index_ops.h"

#include "ed25519.h"
#include "release_index_parse.h"
#include "store_target.h"
#include "update_source.h"
#include "version.h"

#include "nlohmann/json.hpp"

extern "C" {
#include "monocypher/monocypher.h"
}

#include <algorithm>
#include <filesystem>
#include <set>
#include <sstream>
#include <tuple>

namespace dazzle_updater_cli {
namespace {

using json = nlohmann::json;

constexpr int kSupportedSchema = 1;
constexpr const char* kUniversalArch = "universal";

bool IsValidAssetUrl(const std::string& url, bool require_https, std::string* reason) {
  if (url.empty()) {
    *reason = "URL is empty";
    return false;
  }
  for (unsigned char ch : url) {
    if (ch <= 0x20 || ch >= 0x7f) {
      *reason = "URL contains whitespace or control characters";
      return false;
    }
  }
  const std::string lowered = dazzle_updater::ToLowerAscii(url);
  const bool is_https = lowered.rfind("https://", 0) == 0;
  const bool is_http = lowered.rfind("http://", 0) == 0;
  if (!is_https && !is_http) {
    *reason = "URL must start with https:// or http://";
    return false;
  }
  if (require_https && !is_https) {
    *reason = "URL must use https:// (--require-https)";
    return false;
  }
  const size_t scheme_end = url.find("://");
  const size_t authority_start = scheme_end + 3;
  const size_t path_start = url.find_first_of("/?#", authority_start);
  const std::string authority = path_start == std::string::npos
                                    ? url.substr(authority_start)
                                    : url.substr(authority_start, path_start - authority_start);
  if (authority.empty()) {
    *reason = "URL is missing host";
    return false;
  }
  return true;
}

bool IsFormatSupportedForPlatform(const std::string& platform, const std::string& format) {
  const std::vector<std::string> supported = SupportedFormatsForPlatform(platform);
  const std::string lowered = dazzle_updater::ToLowerAscii(format);
  for (const std::string& item : supported) {
    if (item == lowered) {
      return true;
    }
  }
  return false;
}

std::string FormatList(const std::vector<std::string>& items) {
  std::string out;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i > 0) {
      out += ", ";
    }
    out += items[i];
  }
  return out;
}

std::string EffectiveChannel(const json& release, const std::string& root_channel) {
  const auto it = release.find("channel");
  if (it != release.end() && it->is_string()) {
    return dazzle_updater::ToLowerAscii(it->get<std::string>());
  }
  return root_channel;
}

std::string EffectiveDistribution(const json& release, const std::string& root_distribution) {
  const auto it = release.find("distribution");
  if (it != release.end() && it->is_string()) {
    return dazzle_updater::ToLowerAscii(it->get<std::string>());
  }
  return root_distribution;
}

std::vector<std::string> EffectiveDistributions(const json& release,
                                                const std::string& root_distribution) {
  std::vector<std::string> out;
  const auto dists_it = release.find("distributions");
  if (dists_it != release.end() && dists_it->is_array()) {
    for (const json& item : *dists_it) {
      std::string d;
      if (item.is_string()) {
        d = dazzle_updater::ToLowerAscii(item.get<std::string>());
      } else if (item.is_object() && item.contains("distribution") &&
                 item["distribution"].is_string()) {
        d = dazzle_updater::ToLowerAscii(item["distribution"].get<std::string>());
      }
      if (!d.empty() && std::find(out.begin(), out.end(), d) == out.end()) {
        out.push_back(d);
      }
    }
    return out;
  }
  out.push_back(EffectiveDistribution(release, root_distribution));
  return out;
}

std::string AssetArchOrUniversal(const json& asset) {
  const auto it = asset.find("arch");
  if (it != asset.end() && it->is_string() && !it->get<std::string>().empty()) {
    return dazzle_updater::ToLowerAscii(it->get<std::string>());
  }
  return kUniversalArch;
}

std::string ExtractUrlPath(const std::string& url) {
  const size_t scheme_end = url.find("://");
  if (scheme_end == std::string::npos) {
    return "";
  }
  const size_t path_start = url.find('/', scheme_end + 3);
  if (path_start == std::string::npos) {
    return "";
  }
  const size_t end = url.find_first_of("?#", path_start);
  std::string path =
      end == std::string::npos ? url.substr(path_start) : url.substr(path_start, end - path_start);
  while (!path.empty() && path.front() == '/') {
    path.erase(path.begin());
  }
  return path;
}

std::string ExtractUrlBasename(const std::string& url) {
  const std::string path = ExtractUrlPath(url);
  if (path.empty()) {
    return "";
  }
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool HasSafeRelativePath(const std::string& rel) {
  if (rel.empty()) {
    return false;
  }
  size_t pos = 0;
  while (pos < rel.size()) {
    const size_t slash = rel.find('/', pos);
    const std::string seg =
        slash == std::string::npos ? rel.substr(pos) : rel.substr(pos, slash - pos);
    if (seg == ".." || seg == "." || seg.empty() || seg.find('\\') != std::string::npos) {
      return false;
    }
    if (slash == std::string::npos) {
      break;
    }
    pos = slash + 1;
  }
  return true;
}

bool ResolveLocalAssetPath(const std::string& version, const std::string& platform,
                           const std::string& arch, const std::string& url,
                           const ValidateOptions& opts, std::string* resolved_path) {
  const std::string v_key = version + ":" + platform + "/" + arch;
  if (const auto it = opts.asset_files.find(v_key); it != opts.asset_files.end()) {
    *resolved_path = it->second;
    return true;
  }
  const std::string p_key = platform + "/" + arch;
  if (const auto it = opts.asset_files.find(p_key); it != opts.asset_files.end()) {
    *resolved_path = it->second;
    return true;
  }
  const std::string basename = ExtractUrlBasename(url);
  if (!basename.empty()) {
    if (const auto it = opts.asset_files.find(basename); it != opts.asset_files.end()) {
      *resolved_path = it->second;
      return true;
    }
  }
  if (!opts.assets_dir.empty()) {
    const std::filesystem::path base_dir = std::filesystem::u8path(opts.assets_dir);
    const std::string rel = ExtractUrlPath(url);
    if (HasSafeRelativePath(rel)) {
      const std::filesystem::path candidate = base_dir / std::filesystem::u8path(rel);
      std::error_code ec;
      if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
        *resolved_path = candidate.u8string();
        return true;
      }
    }
    if (!basename.empty() && HasSafeRelativePath(basename)) {
      const std::filesystem::path candidate = base_dir / std::filesystem::u8path(basename);
      std::error_code ec;
      if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
        *resolved_path = candidate.u8string();
        return true;
      }
    }
  }
  return false;
}

bool LoadSchema1Json(const std::string& path, json* root_out, std::string* root_channel_out,
                     std::string* root_dist_out, std::string* error) {
  std::string content;
  if (!ReadTextFile(path, &content, error)) {
    return false;
  }
  json root = json::parse(content, nullptr, false);
  if (root.is_discarded() || !root.is_object()) {
    *error = "\"" + path + "\" is not a valid JSON object";
    return false;
  }
  if (!root.contains("schema") || !root["schema"].is_number_integer() ||
      root["schema"].get<int64_t>() != kSupportedSchema) {
    *error = "\"" + path + "\" must have integer \"schema\": 1";
    return false;
  }
  if (!root.contains("releases") || !root["releases"].is_array()) {
    *error = "\"" + path + "\" must have a \"releases\" array";
    return false;
  }
  std::string root_channel = "stable";
  if (root.contains("channel")) {
    if (!root["channel"].is_string()) {
      *error = "\"" + path + "\": top-level \"channel\" must be a string";
      return false;
    }
    root_channel = dazzle_updater::ToLowerAscii(root["channel"].get<std::string>());
    if (!dazzle_updater::IsValidChannel(root_channel)) {
      *error = "\"" + path + "\": invalid top-level \"channel\" \"" + root_channel + "\"";
      return false;
    }
  }
  std::string root_dist = "standalone";
  if (root.contains("distribution")) {
    if (!root["distribution"].is_string()) {
      *error = "\"" + path + "\": top-level \"distribution\" must be a string";
      return false;
    }
    root_dist = dazzle_updater::ToLowerAscii(root["distribution"].get<std::string>());
    if (!dazzle_updater::IsValidDistribution(root_dist)) {
      *error = "\"" + path + "\": invalid top-level \"distribution\" \"" + root_dist + "\"";
      return false;
    }
  }
  *root_out = std::move(root);
  *root_channel_out = root_channel;
  *root_dist_out = root_dist;
  return true;
}

void SortAssetsDeterministically(json* assets) {
  if (!assets->is_array()) {
    return;
  }
  std::sort(assets->begin(), assets->end(), [](const json& a, const json& b) {
    const std::string pa = a.value("platform", "");
    const std::string pb = b.value("platform", "");
    if (pa != pb) {
      return pa < pb;
    }
    const std::string aa = AssetArchOrUniversal(a);
    const std::string ab = AssetArchOrUniversal(b);
    if (aa != ab) {
      return aa < ab;
    }
    return a.value("url", "") < b.value("url", "");
  });
}

void SortReleasesDeterministically(json* releases, const std::string& root_channel,
                                   const std::string& root_dist) {
  if (!releases->is_array()) {
    return;
  }
  for (json& rel : *releases) {
    if (rel.is_object() && rel.contains("assets") && rel["assets"].is_array()) {
      SortAssetsDeterministically(&rel["assets"]);
    }
  }
  std::sort(releases->begin(), releases->end(), [&](const json& a, const json& b) {
    const std::string va_s = a.value("version", "");
    const std::string vb_s = b.value("version", "");
    dazzle_updater::Version va;
    dazzle_updater::Version vb;
    if (dazzle_updater::Version::Parse(va_s, &va) && dazzle_updater::Version::Parse(vb_s, &vb)) {
      const int cmp = va.CompareTo(vb);
      if (cmp != 0) {
        return cmp > 0;  // Newest release first.
      }
    }
    if (va_s != vb_s) {
      return va_s > vb_s;
    }
    const std::string ca = EffectiveChannel(a, root_channel);
    const std::string cb = EffectiveChannel(b, root_channel);
    if (ca != cb) {
      return ca < cb;
    }
    const std::string da = EffectiveDistribution(a, root_dist);
    const std::string db = EffectiveDistribution(b, root_dist);
    return da < db;
  });
}

bool MergeOptionalStringField(json* target, const json& incoming, const char* key,
                              bool allow_replace, const std::string& release_desc,
                              std::string* error) {
  const auto in_it = incoming.find(key);
  if (in_it == incoming.end() || !in_it->is_string() || in_it->get<std::string>().empty()) {
    return true;
  }
  const auto dst_it = target->find(key);
  if (dst_it == target->end() || !dst_it->is_string() || dst_it->get<std::string>().empty()) {
    (*target)[key] = *in_it;
    return true;
  }
  if (dst_it->get<std::string>() != in_it->get<std::string>()) {
    if (!allow_replace) {
      *error = "conflicting \"" + std::string(key) + "\" metadata for release " + release_desc +
               " (pass --allow-replace to overwrite)";
      return false;
    }
    (*target)[key] = *in_it;
  }
  return true;
}

}  // namespace

std::vector<std::string> SupportedFormatsForPlatform(const std::string& platform) {
  const std::string p = dazzle_updater::ToLowerAscii(platform);
  if (p == "macos" || p == "linux") {
    return {"zip"};
  }
  if (p == "windows") {
    return {"exe", "msi"};
  }
  return {};
}

bool IsKnownPlatform(const std::string& platform) {
  const std::string p = dazzle_updater::ToLowerAscii(platform);
  return p == "macos" || p == "windows" || p == "linux" || p == "ios" || p == "android" ||
         p == "ohos";
}

bool IsKnownArch(const std::string& arch) {
  const std::string a = dazzle_updater::ToLowerAscii(arch);
  return a == "x64" || a == "arm64" || a == "x86" || a == "universal";
}

bool HasPrereleaseSuffix(const std::string& version_text) {
  std::string trimmed = TrimAscii(version_text);
  const size_t plus = trimmed.find('+');
  if (plus != std::string::npos) {
    trimmed = trimmed.substr(0, plus);
  }
  return trimmed.find('-') != std::string::npos;
}

bool ParseExpectedTarget(const std::string& spec, const std::string& default_channel,
                         const std::string& default_distribution,
                         const std::string& default_system_version, ExpectedTarget* out,
                         std::string* error) {
  const std::string trimmed = TrimAscii(spec);
  if (trimmed.empty()) {
    *error = "empty target specification";
    return false;
  }

  // Syntax: <platform>/<arch>[@<system_version>][:<channel>[:<distribution>]]
  std::vector<std::string> colon_parts;
  {
    size_t pos = 0;
    while (true) {
      const size_t colon = trimmed.find(':', pos);
      if (colon == std::string::npos) {
        colon_parts.push_back(trimmed.substr(pos));
        break;
      }
      colon_parts.push_back(trimmed.substr(pos, colon - pos));
      pos = colon + 1;
    }
  }
  if (colon_parts.size() > 3) {
    *error = "invalid target \"" + spec +
             "\" (expected <platform>/<arch>[@<system_version>][:<channel>[:<distribution>]])";
    return false;
  }

  std::string platform_arch = colon_parts[0];
  std::string system_version = default_system_version;
  const size_t at = platform_arch.find('@');
  if (at != std::string::npos) {
    system_version = platform_arch.substr(at + 1);
    platform_arch = platform_arch.substr(0, at);
    dazzle_updater::Version parsed_os;
    if (system_version.empty() || !dazzle_updater::Version::Parse(system_version, &parsed_os)) {
      *error = "invalid system version in target \"" + spec + "\"";
      return false;
    }
  }

  const size_t slash = platform_arch.find('/');
  if (slash == std::string::npos || slash == 0 || slash + 1 >= platform_arch.size() ||
      platform_arch.find('/', slash + 1) != std::string::npos) {
    *error = "invalid target \"" + spec + "\" (expected <platform>/<arch>)";
    return false;
  }
  const std::string platform = dazzle_updater::ToLowerAscii(platform_arch.substr(0, slash));
  const std::string arch = dazzle_updater::ToLowerAscii(platform_arch.substr(slash + 1));
  if (!IsKnownPlatform(platform)) {
    *error = "unsupported platform \"" + platform + "\" in target \"" + spec + "\"";
    return false;
  }
  if (arch != "x64" && arch != "arm64" && arch != "x86") {
    *error = "expected concrete client arch (x64, arm64, x86) in target \"" + spec +
             "\", got \"" + arch + "\"";
    return false;
  }

  const std::string channel = colon_parts.size() >= 2 && !colon_parts[1].empty()
                                  ? dazzle_updater::ToLowerAscii(colon_parts[1])
                                  : dazzle_updater::NormalizeChannel(default_channel);
  if (!dazzle_updater::IsValidChannel(channel)) {
    *error = "unsupported channel \"" + channel + "\" in target \"" + spec + "\"";
    return false;
  }

  const std::string distribution = colon_parts.size() >= 3 && !colon_parts[2].empty()
                                       ? dazzle_updater::ToLowerAscii(colon_parts[2])
                                       : dazzle_updater::NormalizeDistribution(default_distribution);
  if (!dazzle_updater::IsValidDistribution(distribution)) {
    *error = "unsupported distribution \"" + distribution + "\" in target \"" + spec + "\"";
    return false;
  }

  out->raw = trimmed;
  out->platform = platform;
  out->arch = arch;
  out->system_version = system_version;
  out->channel = channel;
  out->distribution = distribution;
  return true;
}

bool InitIndex(const IndexInitOptions& opts, std::string* error) {
  if (opts.out_path.empty()) {
    *error = "--out is required";
    return false;
  }
  json root = json::object();
  root["schema"] = kSupportedSchema;
  if (!opts.channel.empty()) {
    const std::string ch = dazzle_updater::ToLowerAscii(opts.channel);
    if (!dazzle_updater::IsValidChannel(ch)) {
      *error = "unsupported channel \"" + opts.channel + "\" (expected stable, beta, or dev)";
      return false;
    }
    root["channel"] = ch;
  }
  if (!opts.distribution.empty()) {
    const std::string dist = dazzle_updater::ToLowerAscii(opts.distribution);
    if (!dazzle_updater::IsValidDistribution(dist)) {
      *error = "unsupported distribution \"" + opts.distribution +
               "\" (expected standalone, appstore, msstore, or testflight)";
      return false;
    }
    root["distribution"] = dist;
  }
  root["releases"] = json::array();
  return WriteFileAtomic(opts.out_path, root.dump(2) + "\n", opts.force, error);
}

bool AddToIndex(const IndexAddOptions& opts, std::string* summary_out, std::string* error) {
  if (opts.version.empty()) {
    *error = "--version is required";
    return false;
  }
  dazzle_updater::Version parsed_version;
  if (!dazzle_updater::Version::Parse(opts.version, &parsed_version)) {
    *error = "invalid version \"" + opts.version + "\"";
    return false;
  }

  const std::string out_path = opts.out_path.empty() ? opts.index_path : opts.out_path;
  if (out_path.empty()) {
    *error = "either --index or --out is required";
    return false;
  }

  json root;
  std::string root_channel = "stable";
  std::string root_dist = "standalone";

  bool load_existing = false;
  if (!opts.index_path.empty()) {
    std::error_code ec;
    const bool exists = std::filesystem::exists(std::filesystem::u8path(opts.index_path), ec);
    if (exists) {
      load_existing = true;
    } else if (!opts.create_if_missing) {
      *error = "index file \"" + opts.index_path +
               "\" does not exist (pass --create or omit --index and use --out)";
      return false;
    }
  }

  if (load_existing) {
    if (!LoadSchema1Json(opts.index_path, &root, &root_channel, &root_dist, error)) {
      return false;
    }
  } else {
    root = json::object();
    root["schema"] = kSupportedSchema;
    if (!opts.default_channel.empty()) {
      const std::string ch = dazzle_updater::ToLowerAscii(opts.default_channel);
      if (!dazzle_updater::IsValidChannel(ch)) {
        *error = "unsupported --default-channel \"" + opts.default_channel + "\"";
        return false;
      }
      root["channel"] = ch;
      root_channel = ch;
    }
    if (!opts.default_distribution.empty()) {
      const std::string dist = dazzle_updater::ToLowerAscii(opts.default_distribution);
      if (!dazzle_updater::IsValidDistribution(dist)) {
        *error = "unsupported --default-distribution \"" + opts.default_distribution + "\"";
        return false;
      }
      root["distribution"] = dist;
      root_dist = dist;
    }
    root["releases"] = json::array();
  }

  const std::string entry_channel =
      opts.channel.empty() ? root_channel : dazzle_updater::ToLowerAscii(opts.channel);
  if (!dazzle_updater::IsValidChannel(entry_channel)) {
    *error = "unsupported channel \"" + opts.channel + "\" (expected stable, beta, or dev)";
    return false;
  }
  const std::string entry_dist =
      opts.distribution.empty() ? root_dist : dazzle_updater::ToLowerAscii(opts.distribution);
  if (!dazzle_updater::IsValidDistribution(entry_dist)) {
    *error = "unsupported distribution \"" + opts.distribution +
             "\" (expected standalone, appstore, msstore, or testflight)";
    return false;
  }

  if (entry_channel == "stable" && HasPrereleaseSuffix(opts.version) &&
      !opts.allow_prerelease_in_stable) {
    *error = "refusing to add prerelease version \"" + opts.version +
             "\" to stable channel (use --channel beta/dev, or pass --allow-prerelease-in-stable)";
    return false;
  }

  std::string release_notes = opts.release_notes;
  if (!opts.release_notes_file.empty()) {
    if (!ReadTextFile(opts.release_notes_file, &release_notes, error)) {
      return false;
    }
  }

  const bool is_store = dazzle_updater::IsStoreDistribution(entry_dist);
  const bool adding_asset = !is_store || !opts.url.empty() || !opts.file_path.empty() ||
                            !opts.platform.empty() || !opts.format.empty();

  json asset;
  std::string asset_platform;
  std::string asset_arch;
  if (adding_asset && !is_store) {
    if (opts.platform.empty()) {
      *error = "--platform is required for standalone assets";
      return false;
    }
    asset_platform = dazzle_updater::ToLowerAscii(opts.platform);
    if (!IsKnownPlatform(asset_platform)) {
      *error = "unsupported platform \"" + opts.platform + "\"";
      return false;
    }
    asset_arch =
        opts.arch.empty() ? std::string(kUniversalArch) : dazzle_updater::ToLowerAscii(opts.arch);
    if (!IsKnownArch(asset_arch)) {
      *error = "unsupported arch \"" + opts.arch + "\" (expected x64, arm64, x86, or universal)";
      return false;
    }
    if (opts.format.empty()) {
      *error = "--format is required for standalone assets";
      return false;
    }
    const std::string asset_format = dazzle_updater::ToLowerAscii(opts.format);
    const std::vector<std::string> supported = SupportedFormatsForPlatform(asset_platform);
    if (!supported.empty() && !IsFormatSupportedForPlatform(asset_platform, asset_format)) {
      *error = "unsupported format \"" + opts.format + "\" for platform \"" + asset_platform +
               "\" (supported: " + FormatList(supported) + ")";
      return false;
    }
    std::string url_error;
    if (!IsValidAssetUrl(opts.url, opts.require_https, &url_error)) {
      *error = "invalid --url: " + url_error;
      return false;
    }
    if (!opts.minimum_system_version.empty()) {
      dazzle_updater::Version min_os;
      if (!dazzle_updater::Version::Parse(opts.minimum_system_version, &min_os)) {
        *error = "invalid --minimum-system-version \"" + opts.minimum_system_version + "\"";
        return false;
      }
    }

    int64_t asset_size = opts.size;
    std::string signature = TrimAscii(opts.signature);
    if (opts.sign) {
      if (!signature.empty()) {
        *error = "cannot combine --sign and --signature";
        return false;
      }
      if (opts.file_path.empty()) {
        *error = "--sign requires --file <package-path>";
        return false;
      }
      uint8_t secret_key[64];
      uint8_t public_key[32];
      if (!LoadPrivateKey(opts.key_source, secret_key, public_key, error)) {
        crypto_wipe(secret_key, sizeof(secret_key));
        crypto_wipe(public_key, sizeof(public_key));
        return false;
      }
      int64_t signed_size = 0;
      const bool signed_ok =
          SignFileStreaming(secret_key, opts.file_path, &signature, &signed_size, error);
      crypto_wipe(secret_key, sizeof(secret_key));
      crypto_wipe(public_key, sizeof(public_key));
      if (!signed_ok) {
        return false;
      }
      if (!opts.has_size) {
        asset_size = signed_size;
      }
    } else {
      if (signature.empty()) {
        *error = "standalone asset requires --signature <base64> or --sign with --file <path>";
        return false;
      }
      if (!IsPlausibleSignature(signature)) {
        *error = "invalid --signature: expected Base64-encoded 64-byte non-zero Ed25519 signature";
        return false;
      }
      if (!opts.file_path.empty()) {
        std::error_code ec;
        const auto fs_path = std::filesystem::u8path(opts.file_path);
        if (!std::filesystem::is_regular_file(fs_path, ec) || ec) {
          *error = "cannot stat --file \"" + opts.file_path + "\"";
          return false;
        }
        const int64_t actual_size = static_cast<int64_t>(std::filesystem::file_size(fs_path, ec));
        if (ec) {
          *error = "cannot read file size of \"" + opts.file_path + "\"";
          return false;
        }
        if (!opts.has_size) {
          asset_size = actual_size;
        } else if (opts.size != actual_size) {
          *error = "--size (" + std::to_string(opts.size) + ") does not match actual size of \"" +
                   opts.file_path + "\" (" + std::to_string(actual_size) + ")";
          return false;
        }
        if (!opts.public_key.empty()) {
          if (!dazzle_updater::IsValidPublicKey(opts.public_key)) {
            *error = "invalid --public-key";
            return false;
          }
          if (!dazzle_updater::VerifyFileSignature(opts.public_key, signature, opts.file_path)) {
            *error = "signature does not match \"" + opts.file_path + "\" for the given public key";
            return false;
          }
        }
      }
    }

    asset = json::object();
    asset["platform"] = asset_platform;
    asset["arch"] = asset_arch;
    if (!opts.minimum_system_version.empty()) {
      asset["minimumSystemVersion"] = opts.minimum_system_version;
    }
    asset["url"] = opts.url;
    if (asset_size > 0) {
      asset["size"] = asset_size;
    }
    asset["format"] = asset_format;
    if (!opts.installer_arguments.empty()) {
      asset["installerArguments"] = opts.installer_arguments;
    }
    asset["signature"] = signature;
  } else if (is_store) {
    if (!opts.store_app_id.empty() || !opts.store_url.empty()) {
      const std::string check_platform = opts.platform.empty() ? "macos" : opts.platform;
      const auto resolved = dazzle_updater::ResolveStoreTarget(
          entry_dist, check_platform, "", "", opts.store_app_id, opts.store_url);
      if (!resolved.valid) {
        *error = "invalid store target: " + resolved.error;
        return false;
      }
    }
  }

  // Locate or create matching release entry for (version, entry_channel, entry_dist).
  json* target_release = nullptr;
  for (json& entry : root["releases"]) {
    if (!entry.is_object()) {
      continue;
    }
    if (entry.value("version", "") == opts.version &&
        EffectiveChannel(entry, root_channel) == entry_channel &&
        EffectiveDistribution(entry, root_dist) == entry_dist && !entry.contains("distributions")) {
      target_release = &entry;
      break;
    }
  }

  if (target_release == nullptr) {
    json entry = json::object();
    entry["version"] = opts.version;
    if (!opts.display_version.empty()) {
      entry["displayVersion"] = opts.display_version;
    }
    if (!opts.channel.empty() || entry_channel != root_channel) {
      entry["channel"] = entry_channel;
    }
    if (!opts.distribution.empty() || entry_dist != root_dist) {
      entry["distribution"] = entry_dist;
    }
    if (!opts.date.empty()) {
      entry["date"] = opts.date;
    }
    if (!release_notes.empty()) {
      entry["releaseNotes"] = release_notes;
    }
    if (!opts.release_notes_url.empty()) {
      entry["releaseNotesUrl"] = opts.release_notes_url;
    }
    if (is_store) {
      if (!opts.platform.empty()) {
        entry["platform"] = dazzle_updater::ToLowerAscii(opts.platform);
      }
      if (!opts.arch.empty()) {
        entry["arch"] = dazzle_updater::ToLowerAscii(opts.arch);
      }
      if (!opts.minimum_system_version.empty()) {
        entry["minimumSystemVersion"] = opts.minimum_system_version;
      }
      if (!opts.store_app_id.empty()) {
        entry["storeAppId"] = opts.store_app_id;
      }
      if (!opts.store_url.empty()) {
        entry["storeUrl"] = opts.store_url;
      }
    }
    entry["assets"] = json::array();
    root["releases"].push_back(std::move(entry));
    target_release = &root["releases"].back();
  } else {
    if (!opts.display_version.empty()) {
      (*target_release)["displayVersion"] = opts.display_version;
    }
    if (!opts.date.empty()) {
      (*target_release)["date"] = opts.date;
    }
    if (!release_notes.empty()) {
      (*target_release)["releaseNotes"] = release_notes;
    }
    if (!opts.release_notes_url.empty()) {
      (*target_release)["releaseNotesUrl"] = opts.release_notes_url;
    }
    if (is_store) {
      if (!opts.store_app_id.empty()) {
        (*target_release)["storeAppId"] = opts.store_app_id;
      }
      if (!opts.store_url.empty()) {
        (*target_release)["storeUrl"] = opts.store_url;
      }
    }
  }

  if (!is_store) {
    if (!target_release->contains("assets") || !(*target_release)["assets"].is_array()) {
      (*target_release)["assets"] = json::array();
    }
    json& assets = (*target_release)["assets"];
    bool replaced = false;
    for (json& existing : assets) {
      if (!existing.is_object()) {
        continue;
      }
      const std::string ep = dazzle_updater::ToLowerAscii(existing.value("platform", ""));
      const std::string ea = AssetArchOrUniversal(existing);
      if (ep == asset_platform && ea == asset_arch) {
        if (!opts.replace_asset) {
          *error = "duplicate asset target " + asset_platform + "/" + asset_arch + " in release " +
                   opts.version + " (" + entry_channel + "/" + entry_dist +
                   "); pass --replace-asset to overwrite";
          return false;
        }
        existing = asset;
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      assets.push_back(asset);
    }
  }

  SortReleasesDeterministically(&root["releases"], root_channel, root_dist);
  if (!WriteFileAtomic(out_path, root.dump(2) + "\n", true, error)) {
    return false;
  }
  if (summary_out != nullptr) {
    if (!is_store) {
      *summary_out = "added " + asset_platform + "/" + asset_arch + " (" +
                     asset.value("format", "") + ") to release " + opts.version + " (" +
                     entry_channel + "/" + entry_dist + ") -> " + out_path;
    } else {
      *summary_out = "added store release " + opts.version + " (" + entry_channel + "/" +
                     entry_dist + ") -> " + out_path;
    }
  }
  return true;
}

bool MergeIndexes(const IndexMergeOptions& opts, int* release_count_out, int* asset_count_out,
                  std::string* error) {
  if (opts.out_path.empty()) {
    *error = "--out is required";
    return false;
  }
  if (opts.input_paths.empty()) {
    *error = "at least one input release index file is required";
    return false;
  }

  std::string out_root_channel = "stable";
  std::string out_root_dist = "standalone";
  json merged = json::object();
  merged["schema"] = kSupportedSchema;
  if (!opts.default_channel.empty()) {
    const std::string ch = dazzle_updater::ToLowerAscii(opts.default_channel);
    if (!dazzle_updater::IsValidChannel(ch)) {
      *error = "unsupported --channel \"" + opts.default_channel + "\"";
      return false;
    }
    merged["channel"] = ch;
    out_root_channel = ch;
  }
  if (!opts.default_distribution.empty()) {
    const std::string dist = dazzle_updater::ToLowerAscii(opts.default_distribution);
    if (!dazzle_updater::IsValidDistribution(dist)) {
      *error = "unsupported --distribution \"" + opts.default_distribution + "\"";
      return false;
    }
    merged["distribution"] = dist;
    out_root_dist = dist;
  }

  // Key: (version, effective_channel, effective_distribution_key)
  using ReleaseKey = std::tuple<std::string, std::string, std::string>;
  std::map<ReleaseKey, json> release_map;

  for (const std::string& input_path : opts.input_paths) {
    json doc;
    std::string doc_channel;
    std::string doc_dist;
    if (!LoadSchema1Json(input_path, &doc, &doc_channel, &doc_dist, error)) {
      return false;
    }

    for (const json& rel : doc["releases"]) {
      if (!rel.is_object()) {
        *error = "\"" + input_path + "\": release entry is not an object";
        return false;
      }
      if (!rel.contains("version") || !rel["version"].is_string() ||
          rel["version"].get<std::string>().empty()) {
        *error = "\"" + input_path + "\": release entry is missing non-empty \"version\"";
        return false;
      }
      const std::string version = rel["version"].get<std::string>();
      dazzle_updater::Version parsed_ver;
      if (!dazzle_updater::Version::Parse(version, &parsed_ver)) {
        *error = "\"" + input_path + "\": invalid release version \"" + version + "\"";
        return false;
      }

      const std::string ch = EffectiveChannel(rel, doc_channel);
      if (!dazzle_updater::IsValidChannel(ch)) {
        *error = "\"" + input_path + "\": invalid channel \"" + ch + "\" on release " + version;
        return false;
      }
      if (ch == "stable" && HasPrereleaseSuffix(version) && !opts.allow_prerelease_in_stable) {
        *error = "\"" + input_path + "\": prerelease version \"" + version +
                 "\" is not allowed in stable channel";
        return false;
      }

      std::string dist_key;
      const bool has_distributions_array = rel.contains("distributions");
      if (has_distributions_array) {
        if (!rel["distributions"].is_array() || rel["distributions"].empty()) {
          *error = "\"" + input_path + "\": release " + version +
                   " has invalid \"distributions\" array";
          return false;
        }
        dist_key = "multi:" + rel["distributions"].dump();
      } else {
        const std::string dist = EffectiveDistribution(rel, doc_dist);
        if (!dazzle_updater::IsValidDistribution(dist)) {
          *error = "\"" + input_path + "\": invalid distribution \"" + dist + "\" on release " +
                   version;
          return false;
        }
        dist_key = dist;
      }

      const std::string release_desc = version + " (" + ch + "/" + dist_key + ")";
      const ReleaseKey key{version, ch, dist_key};

      // Validate input assets and check for intra-file duplicate targets before merging.
      std::vector<json> incoming_assets;
      if (rel.contains("assets")) {
        if (!rel["assets"].is_array()) {
          *error = "\"" + input_path + "\": release " + release_desc + " \"assets\" is not an array";
          return false;
        }
        std::set<std::pair<std::string, std::string>> seen_in_input;
        for (const json& asset : rel["assets"]) {
          if (!asset.is_object()) {
            *error = "\"" + input_path + "\": asset in release " + release_desc + " is not an object";
            return false;
          }
          const std::string p = dazzle_updater::ToLowerAscii(asset.value("platform", ""));
          const std::string a = AssetArchOrUniversal(asset);
          if (!IsKnownPlatform(p)) {
            *error = "\"" + input_path + "\": unsupported platform \"" + p + "\" in release " +
                     release_desc;
            return false;
          }
          if (!IsKnownArch(a)) {
            *error = "\"" + input_path + "\": unsupported arch \"" + a + "\" in release " +
                     release_desc;
            return false;
          }
          if (!seen_in_input.insert({p, a}).second) {
            *error = "\"" + input_path + "\": duplicate asset target " + p + "/" + a +
                     " in release " + release_desc;
            return false;
          }
          json normalized_asset = asset;
          normalized_asset["platform"] = p;
          normalized_asset["arch"] = a;
          if (normalized_asset.contains("format") && normalized_asset["format"].is_string()) {
            normalized_asset["format"] =
                dazzle_updater::ToLowerAscii(normalized_asset["format"].get<std::string>());
          }
          incoming_assets.push_back(std::move(normalized_asset));
        }
      }

      auto existing_it = release_map.find(key);
      if (existing_it == release_map.end()) {
        json entry = rel;
        if (ch != out_root_channel || entry.contains("channel")) {
          entry["channel"] = ch;
        }
        if (!has_distributions_array && (dist_key != out_root_dist || entry.contains("distribution"))) {
          entry["distribution"] = dist_key;
        }
        if (!incoming_assets.empty() || entry.contains("assets")) {
          entry["assets"] = json::array();
          for (json& a : incoming_assets) {
            entry["assets"].push_back(std::move(a));
          }
        }
        release_map.emplace(key, std::move(entry));
      } else {
        json& dst = existing_it->second;
        if (!MergeOptionalStringField(&dst, rel, "displayVersion", opts.allow_replace, release_desc,
                                      error) ||
            !MergeOptionalStringField(&dst, rel, "date", opts.allow_replace, release_desc, error) ||
            !MergeOptionalStringField(&dst, rel, "releaseNotes", opts.allow_replace, release_desc,
                                      error) ||
            !MergeOptionalStringField(&dst, rel, "releaseNotesUrl", opts.allow_replace,
                                      release_desc, error) ||
            !MergeOptionalStringField(&dst, rel, "storeAppId", opts.allow_replace, release_desc,
                                      error) ||
            !MergeOptionalStringField(&dst, rel, "storeUrl", opts.allow_replace, release_desc,
                                      error)) {
          return false;
        }
        if (!incoming_assets.empty()) {
          if (!dst.contains("assets") || !dst["assets"].is_array()) {
            dst["assets"] = json::array();
          }
          json& dst_assets = dst["assets"];
          for (json& incoming_asset : incoming_assets) {
            const std::string p = incoming_asset.value("platform", "");
            const std::string a = AssetArchOrUniversal(incoming_asset);
            bool found = false;
            for (json& existing_asset : dst_assets) {
              if (existing_asset.value("platform", "") == p &&
                  AssetArchOrUniversal(existing_asset) == a) {
                found = true;
                if (!opts.allow_replace) {
                  *error = "duplicate asset target " + p + "/" + a + " when merging release " +
                           release_desc + " from \"" + input_path +
                           "\" (pass --allow-replace to overwrite)";
                  return false;
                }
                existing_asset = std::move(incoming_asset);
                break;
              }
            }
            if (!found) {
              dst_assets.push_back(std::move(incoming_asset));
            }
          }
        }
      }
    }
  }

  json releases_array = json::array();
  int total_assets = 0;
  for (auto& kv : release_map) {
    if (kv.second.contains("assets") && kv.second["assets"].is_array()) {
      total_assets += static_cast<int>(kv.second["assets"].size());
    }
    releases_array.push_back(std::move(kv.second));
  }
  SortReleasesDeterministically(&releases_array, out_root_channel, out_root_dist);
  merged["releases"] = std::move(releases_array);

  if (!WriteFileAtomic(opts.out_path, merged.dump(2) + "\n", true, error)) {
    return false;
  }
  if (release_count_out != nullptr) {
    *release_count_out = static_cast<int>(merged["releases"].size());
  }
  if (asset_count_out != nullptr) {
    *asset_count_out = total_assets;
  }
  return true;
}

ValidationReport ValidateAndPreflightIndex(const ValidateOptions& opts) {
  ValidationReport report;
  auto add_error = [&](const std::string& msg) { report.errors.push_back(msg); };

  if (opts.index_path.empty()) {
    add_error("release index path is required");
    return report;
  }

  const bool verify_local_files = !opts.assets_dir.empty() || !opts.asset_files.empty();
  if (!opts.public_key.empty() && !dazzle_updater::IsValidPublicKey(opts.public_key)) {
    add_error("invalid Ed25519 public key");
  }
  if (verify_local_files && opts.public_key.empty()) {
    add_error("--assets-dir / --asset-file requires --public-key or --public-key-file");
  }
  if (!opts.only_channel.empty()) {
    const std::string ch = dazzle_updater::ToLowerAscii(opts.only_channel);
    if (!dazzle_updater::IsValidChannel(ch)) {
      add_error("invalid --only-channel \"" + opts.only_channel + "\"");
    }
  }
  {
    dazzle_updater::Version cur;
    if (!dazzle_updater::Version::Parse(opts.current_version, &cur)) {
      add_error("invalid --current-version \"" + opts.current_version + "\"");
    }
  }

  std::string document;
  std::string read_error;
  if (!ReadTextFile(opts.index_path, &document, &read_error)) {
    add_error(read_error);
    return report;
  }

  const json root = json::parse(document, nullptr, false);
  if (root.is_discarded() || !root.is_object()) {
    add_error("release index is not a valid JSON object");
    return report;
  }
  if (!root.contains("schema") || !root["schema"].is_number_integer() ||
      root["schema"].get<int64_t>() != kSupportedSchema) {
    add_error("release index must have integer \"schema\": 1");
    return report;
  }
  if (!root.contains("releases") || !root["releases"].is_array()) {
    add_error("release index is missing \"releases\" array");
    return report;
  }

  std::string root_channel = "stable";
  if (root.contains("channel")) {
    if (!root["channel"].is_string()) {
      add_error("top-level \"channel\" must be a string");
    } else {
      root_channel = dazzle_updater::ToLowerAscii(root["channel"].get<std::string>());
      if (!dazzle_updater::IsValidChannel(root_channel)) {
        add_error("invalid top-level \"channel\" \"" + root_channel + "\"");
      }
    }
  }
  std::string root_dist = "standalone";
  if (root.contains("distribution")) {
    if (!root["distribution"].is_string()) {
      add_error("top-level \"distribution\" must be a string");
    } else {
      root_dist = dazzle_updater::ToLowerAscii(root["distribution"].get<std::string>());
      if (!dazzle_updater::IsValidDistribution(root_dist)) {
        add_error("invalid top-level \"distribution\" \"" + root_dist + "\"");
      }
    }
  }

  const json& releases = root["releases"];
  report.release_count = static_cast<int>(releases.size());
  if (releases.empty() && (!opts.allow_empty || opts.strict_preflight)) {
    add_error("release index contains no releases");
  }

  const std::string enforced_channel =
      opts.only_channel.empty() ? std::string() : dazzle_updater::ToLowerAscii(opts.only_channel);
  bool saw_verify_version = opts.verify_version.empty();

  // Track unique (version, channel, distribution) across releases.
  std::set<std::tuple<std::string, std::string, std::string>> seen_releases;
  // Auto-discovered dry-run targets when no explicit --expect targets were given.
  std::vector<ExpectedTarget> auto_targets;
  std::set<std::tuple<std::string, std::string, std::string, std::string>> seen_auto_targets;

  for (size_t idx = 0; idx < releases.size(); ++idx) {
    const json& rel = releases[idx];
    const std::string rel_prefix = "releases[" + std::to_string(idx) + "]";
    if (!rel.is_object()) {
      add_error(rel_prefix + ": release entry must be a JSON object");
      continue;
    }
    if (!rel.contains("version") || !rel["version"].is_string() ||
        rel["version"].get<std::string>().empty()) {
      add_error(rel_prefix + ": missing or non-string \"version\"");
      continue;
    }
    const std::string version = rel["version"].get<std::string>();
    const std::string label = "release " + version + " (" + rel_prefix + ")";
    dazzle_updater::Version parsed_ver;
    if (!dazzle_updater::Version::Parse(version, &parsed_ver)) {
      add_error(label + ": invalid version syntax");
      continue;
    }
    if (!opts.verify_version.empty() && version == opts.verify_version) {
      saw_verify_version = true;
    }

    // Channel validation.
    std::string ch = root_channel;
    if (rel.contains("channel")) {
      if (!rel["channel"].is_string()) {
        add_error(label + ": \"channel\" must be a string");
        continue;
      }
      ch = dazzle_updater::ToLowerAscii(rel["channel"].get<std::string>());
    }
    if (!dazzle_updater::IsValidChannel(ch)) {
      add_error(label + ": unsupported channel \"" + ch + "\"");
      continue;
    }
    if (!enforced_channel.empty() && ch != enforced_channel) {
      add_error(label + ": channel \"" + ch + "\" is not allowed in \"" + enforced_channel +
                "\" feed (--only-channel)");
    }
    if (ch == "stable" && HasPrereleaseSuffix(version) && !opts.allow_prerelease_in_stable) {
      add_error(label + ": prerelease version \"" + version + "\" leaked into stable channel");
    }

    // Distribution validation.
    bool dist_valid = true;
    std::vector<std::string> dists;
    if (rel.contains("distributions")) {
      if (!rel["distributions"].is_array() || rel["distributions"].empty()) {
        add_error(label + ": \"distributions\" must be a non-empty array");
        dist_valid = false;
      } else {
        for (size_t di = 0; di < rel["distributions"].size(); ++di) {
          const json& item = rel["distributions"][di];
          std::string d;
          if (item.is_string()) {
            d = dazzle_updater::ToLowerAscii(item.get<std::string>());
          } else if (item.is_object()) {
            if (!item.contains("distribution") || !item["distribution"].is_string()) {
              add_error(label + ": distributions[" + std::to_string(di) +
                        "] missing \"distribution\"");
              dist_valid = false;
              continue;
            }
            d = dazzle_updater::ToLowerAscii(item["distribution"].get<std::string>());
            if (item.contains("minimumSystemVersion") && item["minimumSystemVersion"].is_string()) {
              dazzle_updater::Version min_os;
              if (!dazzle_updater::Version::Parse(
                      item["minimumSystemVersion"].get<std::string>(), &min_os)) {
                add_error(label + ": distributions[" + std::to_string(di) +
                          "] has invalid minimumSystemVersion");
                dist_valid = false;
              }
            }
            if (dazzle_updater::IsStoreDistribution(d)) {
              const std::string sid = item.value("storeAppId", rel.value("storeAppId", ""));
              const std::string surl = item.value("storeUrl", rel.value("storeUrl", ""));
              if (!sid.empty() || !surl.empty()) {
                const std::string sp = item.value("platform", "macos");
                const auto resolved =
                    dazzle_updater::ResolveStoreTarget(d, sp, "", "", sid, surl);
                if (!resolved.valid) {
                  add_error(label + ": distributions[" + std::to_string(di) +
                            "] invalid store target: " + resolved.error);
                  dist_valid = false;
                }
              }
            }
          } else {
            add_error(label + ": distributions[" + std::to_string(di) +
                      "] must be a string or object");
            dist_valid = false;
            continue;
          }
          if (!dazzle_updater::IsValidDistribution(d)) {
            add_error(label + ": unsupported distribution \"" + d + "\"");
            dist_valid = false;
            continue;
          }
          dists.push_back(d);
        }
      }
    } else {
      std::string d = root_dist;
      if (rel.contains("distribution")) {
        if (!rel["distribution"].is_string()) {
          add_error(label + ": \"distribution\" must be a string");
          dist_valid = false;
        } else {
          d = dazzle_updater::ToLowerAscii(rel["distribution"].get<std::string>());
        }
      }
      if (dist_valid && !dazzle_updater::IsValidDistribution(d)) {
        add_error(label + ": unsupported distribution \"" + d + "\"");
        dist_valid = false;
      } else if (dist_valid) {
        dists.push_back(d);
        if (dazzle_updater::IsStoreDistribution(d)) {
          const std::string sid = rel.value("storeAppId", "");
          const std::string surl = rel.value("storeUrl", "");
          if (!sid.empty() || !surl.empty()) {
            const std::string sp = rel.value("platform", "macos");
            const auto resolved = dazzle_updater::ResolveStoreTarget(d, sp, "", "", sid, surl);
            if (!resolved.valid) {
              add_error(label + ": invalid store target: " + resolved.error);
              dist_valid = false;
            }
          }
        }
      }
    }
    if (!dist_valid) {
      continue;
    }

    bool includes_standalone = false;
    for (const std::string& d : dists) {
      if (d == "standalone") {
        includes_standalone = true;
      }
      if (!seen_releases.insert({version, ch, d}).second) {
        add_error(label + ": duplicate release entry for (" + version + ", " + ch + ", " + d +
                  ")");
      }
    }

    // Asset validation.
    if (rel.contains("assets") && !rel["assets"].is_array()) {
      add_error(label + ": \"assets\" must be an array");
      continue;
    }
    if (includes_standalone && (!rel.contains("assets") || rel["assets"].empty())) {
      add_error(label + ": standalone release has no assets");
      continue;
    }
    if (!rel.contains("assets")) {
      continue;
    }

    const json& assets = rel["assets"];
    std::set<std::pair<std::string, std::string>> seen_targets;
    const bool should_verify_files_for_release =
        verify_local_files && (opts.verify_version.empty() || opts.verify_version == version);

    for (size_t ai = 0; ai < assets.size(); ++ai) {
      ++report.asset_count;
      const json& asset = assets[ai];
      const std::string asset_label = label + " assets[" + std::to_string(ai) + "]";
      if (!asset.is_object()) {
        add_error(asset_label + ": asset must be an object");
        continue;
      }

      if (!asset.contains("platform") || !asset["platform"].is_string() ||
          asset["platform"].get<std::string>().empty()) {
        add_error(asset_label + ": missing \"platform\"");
        continue;
      }
      const std::string platform = dazzle_updater::ToLowerAscii(asset["platform"].get<std::string>());
      if (!IsKnownPlatform(platform)) {
        add_error(asset_label + ": unsupported platform \"" + platform + "\"");
        continue;
      }

      std::string arch = kUniversalArch;
      if (asset.contains("arch")) {
        if (!asset["arch"].is_string() || asset["arch"].get<std::string>().empty()) {
          add_error(asset_label + ": \"arch\" must be a non-empty string");
          continue;
        }
        arch = dazzle_updater::ToLowerAscii(asset["arch"].get<std::string>());
        if (!IsKnownArch(arch)) {
          add_error(asset_label + ": unsupported arch \"" + arch + "\"");
          continue;
        }
      }

      // Reject duplicate (platform, arch) within the same release.
      if (!seen_targets.insert({platform, arch}).second) {
        add_error(label + ": duplicate asset target " + platform + "/" + arch);
      }

      if (!asset.contains("url") || !asset["url"].is_string()) {
        add_error(asset_label + ": missing \"url\"");
      } else {
        std::string url_reason;
        if (!IsValidAssetUrl(asset["url"].get<std::string>(), opts.require_https, &url_reason)) {
          add_error(asset_label + " (" + platform + "/" + arch + "): invalid url: " + url_reason);
        }
      }

      if (!asset.contains("format") || !asset["format"].is_string() ||
          asset["format"].get<std::string>().empty()) {
        add_error(asset_label + " (" + platform + "/" + arch + "): missing \"format\"");
      } else {
        const std::string fmt = dazzle_updater::ToLowerAscii(asset["format"].get<std::string>());
        const std::vector<std::string> supported = SupportedFormatsForPlatform(platform);
        if (!supported.empty() && !IsFormatSupportedForPlatform(platform, fmt)) {
          add_error(asset_label + " (" + platform + "/" + arch + "): unsupported format \"" + fmt +
                    "\" for " + platform + " (supported: " + FormatList(supported) + ")");
        }
      }

      if (asset.contains("minimumSystemVersion")) {
        if (!asset["minimumSystemVersion"].is_string()) {
          add_error(asset_label + ": \"minimumSystemVersion\" must be a string");
        } else {
          dazzle_updater::Version min_os;
          if (!dazzle_updater::Version::Parse(asset["minimumSystemVersion"].get<std::string>(),
                                              &min_os)) {
            add_error(asset_label + ": invalid \"minimumSystemVersion\" \"" +
                      asset["minimumSystemVersion"].get<std::string>() + "\"");
          }
        }
      }

      int64_t declared_size = 0;
      bool has_declared_size = false;
      if (asset.contains("size")) {
        if (!asset["size"].is_number_integer() || asset["size"].get<int64_t>() <= 0) {
          add_error(asset_label + ": \"size\" must be a positive integer");
        } else {
          declared_size = asset["size"].get<int64_t>();
          has_declared_size = true;
        }
      }

      std::string sig;
      bool sig_format_ok = false;
      if (!asset.contains("signature") || !asset["signature"].is_string() ||
          asset["signature"].get<std::string>().empty()) {
        add_error(asset_label + " (" + platform + "/" + arch + "): missing \"signature\"");
      } else {
        sig = TrimAscii(asset["signature"].get<std::string>());
        if (!IsPlausibleSignature(sig)) {
          add_error(asset_label + " (" + platform + "/" + arch +
                    "): invalid \"signature\" (must be Base64 64-byte non-zero Ed25519 signature)");
        } else {
          sig_format_ok = true;
        }
      }

      if (should_verify_files_for_release && !opts.public_key.empty() &&
          dazzle_updater::IsValidPublicKey(opts.public_key) && sig_format_ok &&
          asset.contains("url") && asset["url"].is_string()) {
        std::string local_file;
        const std::string url = asset["url"].get<std::string>();
        if (!ResolveLocalAssetPath(version, platform, arch, url, opts, &local_file)) {
          add_error(asset_label + " (" + platform + "/" + arch +
                    "): local asset file not found for \"" + url + "\"");
        } else {
          std::error_code ec;
          const int64_t actual_size =
              static_cast<int64_t>(std::filesystem::file_size(std::filesystem::u8path(local_file), ec));
          if (ec) {
            add_error(asset_label + " (" + platform + "/" + arch +
                      "): cannot stat local asset \"" + local_file + "\"");
          } else if (has_declared_size && actual_size != declared_size) {
            add_error(asset_label + " (" + platform + "/" + arch +
                      "): size mismatch for \"" + local_file + "\" (index says " +
                      std::to_string(declared_size) + ", file is " + std::to_string(actual_size) +
                      ")");
          } else if (!dazzle_updater::VerifyFileSignature(opts.public_key, sig, local_file)) {
            add_error(asset_label + " (" + platform + "/" + arch +
                      "): Ed25519 signature verification failed for \"" + local_file + "\"");
          } else {
            ++report.verified_asset_count;
          }
        }
      }

      if (includes_standalone && opts.expected_targets.empty()) {
        std::vector<std::string> probe_archs;
        if (arch == kUniversalArch) {
          if (platform == "macos") {
            probe_archs = {"arm64", "x64"};
          } else {
            probe_archs = {"x64"};
          }
        } else {
          probe_archs = {arch};
        }
        for (const std::string& probe_arch : probe_archs) {
          if (seen_auto_targets.insert({platform, probe_arch, ch, "standalone"}).second) {
            ExpectedTarget t;
            t.raw = platform + "/" + probe_arch;
            t.platform = platform;
            t.arch = probe_arch;
            t.system_version = opts.default_system_version;
            t.channel = ch;
            t.distribution = "standalone";
            auto_targets.push_back(std::move(t));
          }
        }
      }
    }
  }

  if (!saw_verify_version) {
    add_error("--verify-version \"" + opts.verify_version + "\" did not match any release in index");
  }

  // Dry-run client selection using the REAL dazzle_updater::ParseReleaseIndex selector.
  const std::vector<ExpectedTarget>& targets =
      opts.expected_targets.empty() ? auto_targets : opts.expected_targets;

  for (const ExpectedTarget& target : targets) {
    dazzle_updater::UpdateQuery query;
    query.current_version = opts.current_version;
    query.platform = target.platform;
    query.arch = target.arch;
    query.system_version = target.system_version;
    query.channel = target.channel;
    query.distribution = target.distribution;
    query.supported_formats = SupportedFormatsForPlatform(target.platform);

    dazzle_updater::Release selected;
    bool found = false;
    std::string parse_error;
    std::string parse_error_code;
    const bool parsed_ok = dazzle_updater::ParseReleaseIndex(
        document, query, &selected, &found, &parse_error, &parse_error_code);

    TargetSelectionReport sel;
    sel.target = target.platform + "/" + target.arch;
    sel.channel = target.channel;
    sel.distribution = target.distribution;
    sel.system_version = target.system_version;

    if (!parsed_ok) {
      sel.passed = false;
      sel.error_code = parse_error_code;
      sel.error = parse_error;
      add_error("preflight selection failed for " + sel.target + " (" + sel.channel + "/" +
                sel.distribution + "): [" + parse_error_code + "] " + parse_error);
    } else if (!found) {
      sel.passed = false;
      sel.error_code = "no-update";
      sel.error = "no installable release selected from current version " + opts.current_version;
      add_error("preflight selection failed for " + sel.target + " (" + sel.channel + "/" +
                sel.distribution +
                (sel.system_version.empty() ? "" : " @" + sel.system_version) + "): " + sel.error);
    } else if (!opts.expect_version.empty() && selected.version != opts.expect_version) {
      sel.passed = false;
      sel.selected_version = selected.version;
      sel.action = selected.action;
      sel.format = selected.format;
      sel.download_url = selected.download_url;
      sel.error_code = "unexpected-version";
      sel.error = "expected version " + opts.expect_version + ", but selector picked " +
                  selected.version;
      add_error("preflight selection failed for " + sel.target + ": " + sel.error);
    } else {
      sel.passed = true;
      sel.selected_version = selected.version;
      sel.action = selected.action;
      sel.format = selected.format;
      sel.download_url = selected.download_url;
      sel.store_url = selected.store_url;
    }
    report.selections.push_back(std::move(sel));
  }

  report.ok = report.errors.empty();
  return report;
}

}  // namespace dazzle_updater_cli
