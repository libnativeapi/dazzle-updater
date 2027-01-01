#pragma once

#include "crypto_cli.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace dazzle_updater_cli {

struct IndexInitOptions {
  std::string out_path;
  std::string channel;       // Optional top-level default channel.
  std::string distribution;  // Optional top-level default distribution.
  bool force = false;
};

struct IndexAddOptions {
  std::string index_path;  // Optional existing index to load and update.
  std::string out_path;    // Output path (defaults to index_path when omitted).
  bool create_if_missing = false;

  // Optional top-level defaults when creating a new index.
  std::string default_channel;
  std::string default_distribution;

  // Release metadata.
  std::string version;
  std::string display_version;
  std::string channel;
  std::string distribution;
  std::string date;
  std::string release_notes;
  std::string release_notes_file;
  std::string release_notes_url;
  std::string store_app_id;
  std::string store_url;

  // Asset metadata (required for standalone unless store-only release).
  std::string platform;
  std::string arch;
  std::string format;
  std::string url;
  std::string file_path;
  int64_t size = 0;
  bool has_size = false;
  std::string signature;
  bool sign = false;
  KeySourceOptions key_source;
  std::string minimum_system_version;
  std::string installer_arguments;

  // Validation / conflict behavior.
  bool replace_asset = false;
  bool allow_prerelease_in_stable = false;
  bool require_https = false;
  std::string public_key;  // Optional verification key when --signature + --file are both given.
};

struct IndexMergeOptions {
  std::vector<std::string> input_paths;
  std::string out_path;
  std::string default_channel;
  std::string default_distribution;
  bool allow_replace = false;
  bool allow_prerelease_in_stable = false;
};

struct ExpectedTarget {
  std::string raw;
  std::string platform;
  std::string arch;
  std::string system_version;
  std::string channel;
  std::string distribution;
};

struct ValidateOptions {
  std::string index_path;
  std::string public_key;
  std::string assets_dir;
  std::map<std::string, std::string> asset_files;  // key -> local file path
  std::string verify_version;  // Optional: scope local file verification to one release version.

  std::string only_channel;  // Optional: reject any release outside this channel.
  bool allow_empty = false;
  bool allow_prerelease_in_stable = false;
  bool require_https = false;
  bool strict_preflight = false;  // True for `preflight`, false for `index validate`.

  // Real selector (ParseReleaseIndex) dry-run parameters.
  std::string current_version = "0.0.0";
  std::string default_channel = "stable";
  std::string default_distribution = "standalone";
  std::string default_system_version;
  std::string expect_version;
  std::vector<ExpectedTarget> expected_targets;
};

struct TargetSelectionReport {
  std::string target;
  std::string channel;
  std::string distribution;
  std::string system_version;
  bool passed = false;
  std::string selected_version;
  std::string action;
  std::string format;
  std::string download_url;
  std::string store_url;
  std::string error_code;
  std::string error;
};

struct ValidationReport {
  bool ok = false;
  int release_count = 0;
  int asset_count = 0;
  int verified_asset_count = 0;
  std::vector<std::string> errors;
  std::vector<TargetSelectionReport> selections;
};

bool ParseExpectedTarget(const std::string& spec, const std::string& default_channel,
                         const std::string& default_distribution,
                         const std::string& default_system_version, ExpectedTarget* out,
                         std::string* error);

std::vector<std::string> SupportedFormatsForPlatform(const std::string& platform);
bool IsKnownPlatform(const std::string& platform);
bool IsKnownArch(const std::string& arch);
bool HasPrereleaseSuffix(const std::string& version_text);

bool InitIndex(const IndexInitOptions& opts, std::string* error);
bool AddToIndex(const IndexAddOptions& opts, std::string* summary_out, std::string* error);
bool MergeIndexes(const IndexMergeOptions& opts, int* release_count_out, int* asset_count_out,
                  std::string* error);
ValidationReport ValidateAndPreflightIndex(const ValidateOptions& opts);

}  // namespace dazzle_updater_cli
