#include "test_support.h"

#include "../src/release_index_parse.h"

#include <string>
#include <vector>

using dazzle_updater::ParseReleaseIndex;
using dazzle_updater::Release;
using dazzle_updater::UpdateQuery;

namespace {

struct Outcome {
  bool ok = false;
  bool found = false;
  std::string error;
  std::string error_code;
  Release release;
};

std::vector<std::string> DefaultFormatsFor(const std::string& platform) {
  if (platform == "windows") {
    return {"exe", "msi"};
  }
  if (platform == "macos" || platform == "linux") {
    return {"zip"};
  }
  return {};
}

Outcome RunWithFormats(const std::string& document, const std::string& current_version,
                       const std::string& platform, const std::string& arch,
                       const std::string& system_version, const std::string& channel,
                       const std::string& distribution,
                       const std::vector<std::string>& supported_formats) {
  UpdateQuery query;
  query.current_version = current_version;
  query.platform = platform;
  query.arch = arch;
  query.system_version = system_version;
  query.channel = channel;
  query.distribution = distribution;
  query.supported_formats = supported_formats;
  Outcome outcome;
  outcome.ok = ParseReleaseIndex(document, query, &outcome.release, &outcome.found, &outcome.error,
                                 &outcome.error_code);
  return outcome;
}

Outcome Run(const std::string& document, const std::string& current_version = "1.0.0",
            const std::string& platform = "macos", const std::string& arch = "arm64",
            const std::string& system_version = "14.5", const std::string& channel = "stable",
            const std::string& distribution = "standalone") {
  return RunWithFormats(document, current_version, platform, arch, system_version, channel,
                        distribution, DefaultFormatsFor(platform));
}

/// Two releases: 1.4.0 has a Windows, a universal and an arm64 mac asset; 1.5.0 needs
/// macOS 15 and is there to be filtered out by a lower system version.
const char* const kTwoReleases = R"json({
  "schema": 1,
  "releases": [
    {
      "version": "1.4.0",
      "displayVersion": "1.4",
      "releaseNotes": "## New",
      "releaseNotesUrl": "https://example.com/changelog#1.4.0",
      "unknownField": {"ignored": true},
      "assets": [
        {"platform": "windows", "arch": "x64", "url": "https://example.com/a.exe",
         "format": "exe", "signature": "c2ln"},
        {"platform": "macos", "arch": "universal", "url": "https://example.com/a-universal.zip",
         "format": "zip", "signature": "dW5p", "size": 10},
        {"platform": "macos", "arch": "arm64", "url": "https://example.com/a-arm64.zip",
         "format": "zip", "signature": "YXJt", "size": 20}
      ]
    },
    {
      "version": "1.5.0",
      "assets": [
        {"platform": "macos", "arch": "arm64", "url": "https://example.com/b-arm64.zip",
         "format": "zip", "signature": "Yi1hcm0=", "size": 30, "minimumSystemVersion": "15.0"}
      ]
    }
  ]
})json";

}  // namespace

DAZZLE_TEST(release_index_picks_the_newest_applicable_release) {
  const Outcome outcome = Run(kTwoReleases, "1.0.0", "macos", "arm64", "14.5");
  EXPECT_TRUE(outcome.ok);
  EXPECT_TRUE(outcome.found);
  EXPECT_EQ(outcome.release.version, std::string("1.4.0"));
  EXPECT_EQ(outcome.release.display_version, std::string("1.4"));
  EXPECT_EQ(outcome.release.release_notes, std::string("## New"));
  EXPECT_EQ(outcome.release.release_notes_url, std::string("https://example.com/changelog#1.4.0"));
  // The exact architecture wins over the universal build of the same release.
  EXPECT_EQ(outcome.release.download_url, std::string("https://example.com/a-arm64.zip"));
  EXPECT_EQ(outcome.release.size, static_cast<int64_t>(20));
  EXPECT_EQ(outcome.release.signature, std::string("YXJt"));
  EXPECT_EQ(outcome.release.format, std::string("zip"));
}

DAZZLE_TEST(release_index_falls_back_to_a_universal_asset) {
  const Outcome outcome = Run(kTwoReleases, "1.0.0", "macos", "x64", "14.5");
  EXPECT_TRUE(outcome.ok);
  EXPECT_TRUE(outcome.found);
  EXPECT_EQ(outcome.release.version, std::string("1.4.0"));
  EXPECT_EQ(outcome.release.download_url, std::string("https://example.com/a-universal.zip"));
}

DAZZLE_TEST(release_index_honours_minimum_system_version) {
  // With macOS 15 the newer release applies, and it is picked.
  const Outcome newer = Run(kTwoReleases, "1.0.0", "macos", "arm64", "15.0");
  EXPECT_TRUE(newer.ok);
  EXPECT_TRUE(newer.found);
  EXPECT_EQ(newer.release.version, std::string("1.5.0"));

  // An unknown system version cannot be held back by a minimum.
  const Outcome unknown = Run(kTwoReleases, "1.0.0", "macos", "arm64", "");
  EXPECT_TRUE(unknown.ok);
  EXPECT_TRUE(unknown.found);
  EXPECT_EQ(unknown.release.version, std::string("1.5.0"));
}

DAZZLE_TEST(release_index_reports_being_up_to_date) {
  const Outcome outcome = Run(kTwoReleases, "1.6.0");
  EXPECT_TRUE(outcome.ok);
  EXPECT_FALSE(outcome.found);
  EXPECT_EQ(outcome.release.version, std::string(""));
}

DAZZLE_TEST(release_index_ignores_other_platforms) {
  const Outcome outcome = Run(kTwoReleases, "1.0.0", "linux", "x64", "14.5");
  EXPECT_TRUE(outcome.ok);
  EXPECT_FALSE(outcome.found);
}

DAZZLE_TEST(release_index_skips_broken_releases_and_assets) {
  const char* const document = R"json({
    "schema": 1,
    "releases": [
      {"version": "1.x", "assets": [
        {"platform": "macos", "url": "https://example.com/bad.zip", "format": "zip", "signature": "x"}]},
      {"version": "1.1.0", "assets": [
        {"platform": "macos", "url": "https://example.com/no-signature.zip", "format": "zip"},
        {"platform": "macos", "arch": "arm64", "url": "https://example.com/ok.zip", "format": "zip", "signature": "b2s="}]},
      {"version": "1.2.0", "assets": "not an array"},
      {"displayVersion": "1.3", "assets": []}
    ]
  })json";
  const Outcome outcome = Run(document, "1.0.0");
  EXPECT_TRUE(outcome.ok);
  EXPECT_TRUE(outcome.found);
  EXPECT_EQ(outcome.release.version, std::string("1.1.0"));
  // displayVersion defaults to version when the release does not set one.
  EXPECT_EQ(outcome.release.display_version, std::string("1.1.0"));
  EXPECT_EQ(outcome.release.download_url, std::string("https://example.com/ok.zip"));
}

DAZZLE_TEST(release_index_reports_an_unusable_document) {
  const Outcome not_json = Run("this is not json");
  EXPECT_FALSE(not_json.ok);
  EXPECT_EQ(not_json.error_code, std::string("invalid-index"));

  const Outcome wrong_schema = Run(R"json({"schema": 2, "releases": []})json");
  EXPECT_FALSE(wrong_schema.ok);
  EXPECT_EQ(wrong_schema.error_code, std::string("invalid-index"));

  const Outcome no_schema = Run(R"json({"releases": []})json");
  EXPECT_FALSE(no_schema.ok);
  EXPECT_EQ(no_schema.error_code, std::string("invalid-index"));

  const Outcome no_releases = Run(R"json({"schema": 1})json");
  EXPECT_FALSE(no_releases.ok);
  EXPECT_EQ(no_releases.error_code, std::string("invalid-index"));

  const Outcome empty_document = Run("");
  EXPECT_FALSE(empty_document.ok);
  EXPECT_EQ(empty_document.error_code, std::string("invalid-index"));
}

DAZZLE_TEST(release_index_rejects_an_invalid_current_version) {
  const Outcome outcome = Run(kTwoReleases, "not a version");
  EXPECT_FALSE(outcome.ok);
  EXPECT_EQ(outcome.error_code, std::string("invalid-version"));
}

DAZZLE_TEST(release_index_selects_by_channel_and_distribution_intersection) {
  const char* const document = R"json({
    "schema": 1,
    "releases": [
      {
        "version": "1.2.0",
        "channel": "stable",
        "releaseNotes": "Standalone 1.2.0",
        "assets": [
          {"platform": "windows", "arch": "x64", "url": "https://example.com/1.2.0.exe",
           "format": "exe", "signature": "c2lnMTI="},
          {"platform": "macos", "arch": "arm64", "url": "https://example.com/1.2.0.zip",
           "format": "zip", "signature": "c2lnMTI="}
        ]
      },
      {
        "version": "1.1.0",
        "channel": "stable",
        "releaseNotes": "Multi-distribution 1.1.0",
        "distributions": [
          {"distribution": "standalone"},
          {"distribution": "appstore", "platform": "macos", "storeAppId": "6448123456"},
          {"distribution": "msstore", "platform": "windows", "storeAppId": "9NBLGGH4NNS1"}
        ],
        "assets": [
          {"platform": "windows", "arch": "x64", "url": "https://example.com/1.1.0.exe",
           "format": "exe", "signature": "c2lnMTE="},
          {"platform": "macos", "arch": "arm64", "url": "https://example.com/1.1.0.zip",
           "format": "zip", "signature": "c2lnMTE="}
        ]
      },
      {
        "version": "2.0.0-beta.1",
        "channel": "beta",
        "distribution": "testflight",
        "storeUrl": "https://testflight.apple.com/join/AbCdEf12",
        "releaseNotes": "TestFlight beta",
        "assets": []
      },
      {
        "version": "2.1.0-dev.1",
        "channel": "dev",
        "distribution": "standalone",
        "assets": [
          {"platform": "macos", "arch": "arm64", "url": "https://example.com/2.1.0-dev.zip",
           "format": "zip", "signature": "ZGV2"}
        ]
      }
    ]
  })json";

  // Default stable + standalone selects 1.2.0 standalone, not beta/dev.
  const Outcome stable_standalone = Run(document, "1.0.0", "windows", "x64", "10.0.22631",
                                        "stable", "standalone");
  EXPECT_TRUE(stable_standalone.ok);
  EXPECT_TRUE(stable_standalone.found);
  EXPECT_EQ(stable_standalone.release.version, std::string("1.2.0"));
  EXPECT_EQ(stable_standalone.release.channel, std::string("stable"));
  EXPECT_EQ(stable_standalone.release.distribution, std::string("standalone"));
  EXPECT_EQ(stable_standalone.release.action, std::string("install"));

  // Microsoft Store 1.0.0 gets 1.1.0 open-store, NOT 1.2.0 standalone EXE.
  const Outcome msstore_100 = Run(document, "1.0.0", "windows", "x64", "10.0.22631",
                                  "stable", "msstore");
  EXPECT_TRUE(msstore_100.ok);
  EXPECT_TRUE(msstore_100.found);
  EXPECT_EQ(msstore_100.release.version, std::string("1.1.0"));
  EXPECT_EQ(msstore_100.release.action, std::string("open-store"));
  EXPECT_EQ(msstore_100.release.distribution, std::string("msstore"));
  EXPECT_EQ(msstore_100.release.store_app_id, std::string("9NBLGGH4NNS1"));
  // Even though 1.1.0 also has standalone assets, store release carries zero installer fields.
  EXPECT_EQ(msstore_100.release.download_url, std::string(""));
  EXPECT_EQ(msstore_100.release.signature, std::string(""));
  EXPECT_EQ(msstore_100.release.size, static_cast<int64_t>(0));

  // Microsoft Store 1.1.0 is up to date even though standalone 1.2.0 exists.
  const Outcome msstore_110 = Run(document, "1.1.0", "windows", "x64", "10.0.22631",
                                  "stable", "msstore");
  EXPECT_TRUE(msstore_110.ok);
  EXPECT_FALSE(msstore_110.found);

  // beta + testflight selects ONLY TestFlight beta with assets: [].
  const Outcome beta_tf = Run(document, "1.0.0", "macos", "arm64", "14.5", "beta", "testflight");
  EXPECT_TRUE(beta_tf.ok);
  EXPECT_TRUE(beta_tf.found);
  EXPECT_EQ(beta_tf.release.version, std::string("2.0.0-beta.1"));
  EXPECT_EQ(beta_tf.release.channel, std::string("beta"));
  EXPECT_EQ(beta_tf.release.distribution, std::string("testflight"));
  EXPECT_EQ(beta_tf.release.action, std::string("open-store"));
  EXPECT_EQ(beta_tf.release.store_url, std::string("https://testflight.apple.com/join/AbCdEf12"));

  // Switching back from 2.0.0-beta.1 to stable does not downgrade.
  const Outcome back_to_stable =
      Run(document, "2.0.0-beta.1", "macos", "arm64", "14.5", "stable", "standalone");
  EXPECT_TRUE(back_to_stable.ok);
  EXPECT_FALSE(back_to_stable.found);

  // No cross-channel fallback: beta + standalone has no matching release.
  const Outcome beta_standalone =
      Run(document, "1.0.0", "macos", "arm64", "14.5", "beta", "standalone");
  EXPECT_TRUE(beta_standalone.ok);
  EXPECT_FALSE(beta_standalone.found);

  // App Store on macOS matches 1.1.0, on Windows does not (platform filtered).
  const Outcome appstore_mac = Run(document, "1.0.0", "macos", "arm64", "14.5", "stable", "appstore");
  EXPECT_TRUE(appstore_mac.ok);
  EXPECT_TRUE(appstore_mac.found);
  EXPECT_EQ(appstore_mac.release.version, std::string("1.1.0"));
  EXPECT_EQ(appstore_mac.release.store_app_id, std::string("6448123456"));

  const Outcome appstore_win =
      Run(document, "1.0.0", "windows", "x64", "10.0.22631", "stable", "appstore");
  EXPECT_TRUE(appstore_win.ok);
  EXPECT_FALSE(appstore_win.found);
}

DAZZLE_TEST(release_index_legacy_and_empty_asset_guards) {
  // Legacy index has no channel/distribution: only matches stable + standalone.
  const Outcome legacy_store = Run(kTwoReleases, "1.0.0", "macos", "arm64", "14.5",
                                   "stable", "appstore");
  EXPECT_TRUE(legacy_store.ok);
  EXPECT_FALSE(legacy_store.found);

  const Outcome legacy_beta = Run(kTwoReleases, "1.0.0", "macos", "arm64", "14.5",
                                  "beta", "standalone");
  EXPECT_TRUE(legacy_beta.ok);
  EXPECT_FALSE(legacy_beta.found);

  // Standalone release with assets: [] is never selected.
  const char* const empty_standalone = R"json({
    "schema": 1,
    "releases": [
      {"version": "2.0.0", "channel": "stable", "distribution": "standalone", "assets": []}
    ]
  })json";
  const Outcome standalone_empty = Run(empty_standalone, "1.0.0", "macos", "arm64", "14.5",
                                       "stable", "standalone");
  EXPECT_TRUE(standalone_empty.ok);
  EXPECT_FALSE(standalone_empty.found);

  // Store release with assets: [] succeeds for all three store distributions.
  for (const char* dist : {"appstore", "msstore", "testflight"}) {
    const std::string doc = std::string(R"json({"schema": 1, "releases": [{"version": "2.0.0", "channel": "stable", "distribution": ")json") +
                            dist + R"json(", "assets": []}]})json";
    const Outcome out = Run(doc, "1.0.0", "macos", "arm64", "14.5", "stable", dist);
    EXPECT_TRUE(out.ok);
    EXPECT_TRUE(out.found);
    EXPECT_EQ(out.release.action, std::string("open-store"));
    EXPECT_EQ(out.release.distribution, std::string(dist));
  }
}

DAZZLE_TEST(release_index_rejects_invalid_channel_or_distribution) {
  const Outcome bad_channel = Run(kTwoReleases, "1.0.0", "macos", "arm64", "14.5", "nightly", "standalone");
  EXPECT_FALSE(bad_channel.ok);
  EXPECT_EQ(bad_channel.error_code, std::string("invalid-channel"));

  const Outcome bad_dist = Run(kTwoReleases, "1.0.0", "macos", "arm64", "14.5", "stable", "dmg");
  EXPECT_FALSE(bad_dist.ok);
  EXPECT_EQ(bad_dist.error_code, std::string("invalid-distribution"));
}

DAZZLE_TEST(release_index_skips_higher_version_with_unsupported_format) {
  const char* const document = R"json({
    "schema": 1,
    "releases": [
      {
        "version": "1.5.0",
        "assets": [
          {"platform": "macos", "arch": "arm64", "url": "https://example.com/1.5.0.zip",
           "format": "ZIP", "signature": "c2lnMTU="}
        ]
      },
      {
        "version": "2.0.0",
        "assets": [
          {"platform": "macos", "arch": "arm64", "url": "https://example.com/2.0.0.dmg",
           "format": "dmg", "signature": "c2lnMjA="}
        ]
      }
    ]
  })json";
  const Outcome outcome = Run(document, "1.0.0", "macos", "arm64", "14.5");
  EXPECT_TRUE(outcome.ok);
  EXPECT_TRUE(outcome.found);
  EXPECT_EQ(outcome.release.version, std::string("1.5.0"));
  EXPECT_EQ(outcome.release.format, std::string("zip"));
  EXPECT_EQ(outcome.release.download_url, std::string("https://example.com/1.5.0.zip"));
}

DAZZLE_TEST(release_index_falls_back_to_universal_when_exact_arch_format_is_unsupported) {
  const char* const document = R"json({
    "schema": 1,
    "releases": [
      {
        "version": "2.0.0",
        "assets": [
          {"platform": "macos", "arch": "arm64", "url": "https://example.com/2.0.0-arm64.dmg",
           "format": "dmg", "signature": "ZG1n"},
          {"platform": "macos", "arch": "universal", "url": "https://example.com/2.0.0-universal.zip",
           "format": "zip", "signature": "emlw"}
        ]
      }
    ]
  })json";
  const Outcome outcome = Run(document, "1.0.0", "macos", "arm64", "14.5");
  EXPECT_TRUE(outcome.ok);
  EXPECT_TRUE(outcome.found);
  EXPECT_EQ(outcome.release.version, std::string("2.0.0"));
  EXPECT_EQ(outcome.release.format, std::string("zip"));
  EXPECT_EQ(outcome.release.download_url, std::string("https://example.com/2.0.0-universal.zip"));
}

DAZZLE_TEST(release_index_diagnoses_when_all_compatible_assets_have_unsupported_formats) {
  const char* const document = R"json({
    "schema": 1,
    "releases": [
      {
        "version": "2.0.0",
        "assets": [
          {"platform": "macos", "arch": "arm64", "url": "https://example.com/2.0.0.dmg",
           "format": "dmg", "signature": "ZG1n"},
          {"platform": "macos", "arch": "universal", "url": "https://example.com/2.0.0.pkg",
           "format": "pkg", "signature": "cGtn"}
        ]
      }
    ]
  })json";
  const Outcome outcome = Run(document, "1.0.0", "macos", "arm64", "14.5");
  EXPECT_FALSE(outcome.ok);
  EXPECT_FALSE(outcome.found);
  EXPECT_EQ(outcome.error_code, std::string("unsupported-format"));
  EXPECT_TRUE(outcome.error.find("dmg") != std::string::npos);
  EXPECT_TRUE(outcome.error.find("pkg") != std::string::npos);
  EXPECT_TRUE(outcome.error.find("zip") != std::string::npos);

  // Empty supported_formats also reports a diagnostic reason rather than silently up to date.
  const Outcome no_installer =
      RunWithFormats(kTwoReleases, "1.0.0", "macos", "arm64", "14.5", "stable", "standalone", {});
  EXPECT_FALSE(no_installer.ok);
  EXPECT_EQ(no_installer.error_code, std::string("unsupported-format"));
  EXPECT_TRUE(no_installer.error.find("zip") != std::string::npos);
}

DAZZLE_TEST(testflight_build_comparison_is_opt_in_and_scoped_to_testflight) {
  UpdateQuery query;
  query.current_version = "1.0.0+9";
  query.distribution = "testflight";
  const auto check = [&](const std::string& releases) {
    Outcome out;
    out.ok = ParseReleaseIndex(R"({"schema":1,"releases":[)" + releases + "]}",
                               query, &out.release, &out.found, &out.error, &out.error_code);
    EXPECT_TRUE(out.ok);
    return out;
  };
  const std::string build = R"({"version":"1.0.0+10","displayVersion":"1.0",
    "distributions":["testflight","appstore","msstore"],"assets":[]})";
  EXPECT_FALSE(check(build).found);
  query.compare_testflight_builds = true;
  const auto result = check(build);
  EXPECT_TRUE(result.found);
  EXPECT_EQ(result.release.version, std::string("1.0.0+10"));
  EXPECT_EQ(result.release.display_version, std::string("1.0+10"));
  EXPECT_EQ(result.release.action, std::string("open-store"));
  EXPECT_TRUE(result.release.download_url.empty());
  for (const char* current : {"1.0+10", "1.0+11", "1.0", "1.0+abc", "1.0+2..1",
                              "1.0+18446744073709551616", "1.1+1"}) {
    query.current_version = current;
    EXPECT_FALSE(check(build).found);
  }
  query.current_version = "1.0+9";
  for (const char* distribution : {"appstore", "msstore"}) {
    query.distribution = distribution;
    EXPECT_FALSE(check(build).found);
  }
  query.distribution = "standalone";
  query.platform = "macos";
  query.supported_formats = {"zip"};
  EXPECT_FALSE(check(R"({"version":"1.0+10","assets":[{"platform":"macos","url":"u",
                         "format":"zip","signature":"s"}]})").found);
}

DAZZLE_TEST(testflight_build_selection_orders_marketing_version_then_numeric_segments) {
  UpdateQuery query;
  query.distribution = "testflight";
  query.compare_testflight_builds = true;
  query.current_version = "1.0+1.9";
  const auto pick = [&](const std::string& releases) {
    Outcome out;
    EXPECT_TRUE(ParseReleaseIndex(R"({"schema":1,"distribution":"testflight","releases":[)" +
                                      releases + "]}",
                                  query, &out.release, &out.found, &out.error, &out.error_code));
    return out.release.version;
  };
  EXPECT_TRUE(pick(R"({"version":"1.0+01.09.0"},{"version":"1.0+1.8.99"},{"version":"1.0"},
    {"version":"1.0+abc"},{"version":"1.0+2-beta"},{"version":"1.0+3..2"},
    {"version":"0.9+99"},{"version":"1.0-beta+999"})").empty());
  EXPECT_EQ(pick(R"({"version":"1.0+1.10"},{"version":"1.0+1.10.1"},{"version":"1.0+1.9.9"},
    {"version":"1.0+100","channel":"beta"},{"version":"1.0+200","platform":"windows"})"),
    std::string("1.0+1.10.1"));
  EXPECT_EQ(pick(R"({"version":"1.1"},{"version":"1.0+99"})"), std::string("1.1"));
  EXPECT_EQ(pick(R"({"version":"1.1+abc"},{"version":"1.1+2"},{"version":"1.1+1"},
    {"version":"1.1"},{"version":"1.0+100"})"), std::string("1.1+2"));
}
