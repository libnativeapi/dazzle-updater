#include "test_support.h"

#include "../src/foundation/system.h"
#include "../src/release_index_source.h"
#include "../src/store_target.h"
#include "../src/update_source.h"
#include "../src/updater.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using dazzle_updater::BuildReleaseIndexRequestUrl;
using dazzle_updater::RegisterUpdateSource;
using dazzle_updater::Release;
using dazzle_updater::ReleaseIndexSource;
using dazzle_updater::ResolveStoreTarget;
using dazzle_updater::SetExternalUrlOpenerForTesting;
using dazzle_updater::StoreTarget;
using dazzle_updater::UpdateQuery;
using dazzle_updater::Updater;
using dazzle_updater::UpdateSource;

namespace {

// RFC 8032, section 7.1, test 1: a real key, so the configuration checks pass.
const char* const kPublicKey = "11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=";

/// In-memory UpdateSource for testing Updater's channel/distribution/store flows without network.
class FakeUpdateSource final : public UpdateSource {
 public:
  bool ok = true;
  bool found = false;
  Release release;
  UpdateQuery last_query;
  std::string error;
  std::string error_code;

  bool FindUpdate(const UpdateQuery& query, Release* out_release, bool* out_found,
                  std::string* out_error, std::string* out_error_code) override {
    last_query = query;
    if (!ok) {
      *out_error = error;
      *out_error_code = error_code;
      return false;
    }
    *out_found = found;
    if (found) {
      *out_release = release;
    }
    return true;
  }
};

FakeUpdateSource& FakeSource() {
  static FakeUpdateSource source;
  static const bool registered = [] {
    RegisterUpdateSource("test-fake", &source);
    return true;
  }();
  (void)registered;
  return source;
}

/// The state these tests expect the singleton to start each test in.
void ResetUpdater() {
  SetExternalUrlOpenerForTesting(nullptr);
  Updater& updater = Updater::GetInstance();
  updater.SetSource("");
  updater.SetCurrentVersion("1.0.0");
  updater.SetPublicKey(kPublicKey);
  updater.SetChannel("");
  updater.SetDistribution("");
  updater.SetStoreAppId("");
  updater.SetStoreUrl("");
  ReleaseIndexSource::GetInstance().SetUrl("");
  ReleaseIndexSource::GetInstance().SetAcceptLanguage("");
}

}  // namespace

DAZZLE_TEST(updater_defaults_the_source_to_the_release_index) {
  Updater& updater = Updater::GetInstance();
  updater.SetSource("");
  EXPECT_EQ(updater.GetSource(), std::string("release-index"));
  updater.SetSource("appcast");
  EXPECT_EQ(updater.GetSource(), std::string("appcast"));
  updater.SetSource("");
}

DAZZLE_TEST(updater_round_trips_the_public_key) {
  Updater& updater = Updater::GetInstance();
  updater.SetPublicKey("abc");
  EXPECT_EQ(updater.GetPublicKey(), std::string("abc"));
  updater.SetPublicKey("");
  EXPECT_EQ(updater.GetPublicKey(), std::string(""));
  ResetUpdater();
}

DAZZLE_TEST(updater_fails_on_a_source_that_is_not_registered) {
  ResetUpdater();
  Updater& updater = Updater::GetInstance();
  updater.SetSource("nope");
  EXPECT_FALSE(updater.CheckForUpdates());
  EXPECT_EQ(updater.GetErrorCode(), std::string("unknown-source"));
  EXPECT_FALSE(updater.GetErrorMessage().empty());
  updater.SetSource("");
}

DAZZLE_TEST(updater_fails_when_the_release_index_url_is_empty) {
  ResetUpdater();
  EXPECT_FALSE(Updater::GetInstance().CheckForUpdates());
  EXPECT_EQ(Updater::GetInstance().GetErrorCode(), std::string("invalid-index"));
  EXPECT_TRUE(Updater::GetInstance().GetErrorMessage().size() > 0);
}

DAZZLE_TEST(updater_starts_out_with_nothing_found) {
  ResetUpdater();
  Updater& updater = Updater::GetInstance();
  EXPECT_FALSE(updater.IsUpdateAvailable());
  EXPECT_FALSE(updater.IsUpdateDownloaded());
  EXPECT_EQ(updater.GetUpdateVersion(), std::string(""));
  EXPECT_EQ(updater.GetUpdateDisplayVersion(), std::string(""));
  EXPECT_EQ(updater.GetUpdateReleaseNotes(), std::string(""));
  EXPECT_EQ(updater.GetUpdateSize(), static_cast<int64_t>(0));
}

DAZZLE_TEST(updater_refuses_actions_in_the_wrong_order) {
  ResetUpdater();
  Updater& updater = Updater::GetInstance();
  EXPECT_FALSE(updater.DownloadUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("no-update"));
  EXPECT_FALSE(updater.InstallUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("no-update"));
}

DAZZLE_TEST(updater_cancel_does_nothing_without_a_download) {
  ResetUpdater();
  Updater& updater = Updater::GetInstance();
  updater.CancelDownload();
  EXPECT_EQ(updater.GetDownloadProgress(), 0.0);
  // The next download resets the flag, so a check still behaves normally afterwards.
  EXPECT_FALSE(updater.CheckForUpdates());
  EXPECT_EQ(updater.GetErrorCode(), std::string("invalid-index"));
}

DAZZLE_TEST(updater_round_trips_channel_distribution_and_store_settings) {
  ResetUpdater();
  Updater& updater = Updater::GetInstance();
  EXPECT_EQ(updater.GetChannel(), std::string("stable"));
  EXPECT_EQ(updater.GetDistribution(), std::string("standalone"));
  EXPECT_EQ(updater.GetStoreAppId(), std::string(""));
  EXPECT_EQ(updater.GetStoreUrl(), std::string(""));

  updater.SetChannel("BETA");
  EXPECT_EQ(updater.GetChannel(), std::string("beta"));
  updater.SetChannel("");
  EXPECT_EQ(updater.GetChannel(), std::string("stable"));

  updater.SetDistribution("TestFlight");
  EXPECT_EQ(updater.GetDistribution(), std::string("testflight"));
  updater.SetDistribution("");
  EXPECT_EQ(updater.GetDistribution(), std::string("standalone"));

  updater.SetStoreAppId("6448123456");
  EXPECT_EQ(updater.GetStoreAppId(), std::string("6448123456"));
  updater.SetStoreUrl("https://apps.apple.com/app/id6448123456");
  EXPECT_EQ(updater.GetStoreUrl(), std::string("https://apps.apple.com/app/id6448123456"));
  ResetUpdater();
}

DAZZLE_TEST(release_index_source_accept_language_validates_and_clears) {
  ResetUpdater();
  auto& source = ReleaseIndexSource::GetInstance();
  EXPECT_EQ(source.GetAcceptLanguage(), std::string(""));

  source.SetAcceptLanguage("zh-Hans");
  EXPECT_EQ(source.GetAcceptLanguage(), std::string("zh-Hans"));

  // Rejects CR/LF, control characters, and non-ASCII bytes without clobbering prior value.
  source.SetAcceptLanguage("en-US\r\nX-Injected: 1");
  EXPECT_EQ(source.GetAcceptLanguage(), std::string("zh-Hans"));
  source.SetAcceptLanguage("en-US\n");
  EXPECT_EQ(source.GetAcceptLanguage(), std::string("zh-Hans"));
  source.SetAcceptLanguage(std::string("en\x01US", 5));
  EXPECT_EQ(source.GetAcceptLanguage(), std::string("zh-Hans"));
  source.SetAcceptLanguage("中文");
  EXPECT_EQ(source.GetAcceptLanguage(), std::string("zh-Hans"));

  source.SetAcceptLanguage("zh-Hant");
  EXPECT_EQ(source.GetAcceptLanguage(), std::string("zh-Hant"));
  source.SetAcceptLanguage("");
  EXPECT_EQ(source.GetAcceptLanguage(), std::string(""));
}

DAZZLE_TEST(release_index_request_url_appends_query_params_without_duplicating) {
  EXPECT_EQ(BuildReleaseIndexRequestUrl("https://example.com/releases/index.json", "beta", "testflight"),
            std::string("https://example.com/releases/index.json?channel=beta&distribution=testflight"));
  EXPECT_EQ(BuildReleaseIndexRequestUrl("https://example.com/releases/index.json?foo=1", "stable", "standalone"),
            std::string("https://example.com/releases/index.json?foo=1&channel=stable&distribution=standalone"));
  EXPECT_EQ(BuildReleaseIndexRequestUrl(
                "https://example.com/releases/index.json?channel=stable&distribution=standalone",
                "beta", "testflight"),
            std::string("https://example.com/releases/index.json?channel=stable&distribution=standalone"));
  EXPECT_EQ(BuildReleaseIndexRequestUrl("https://example.com/releases/index.json#top", "dev", "msstore"),
            std::string("https://example.com/releases/index.json?channel=dev&distribution=msstore#top"));
}

DAZZLE_TEST(store_target_resolution_validates_and_prioritizes_host) {
  // Host app ID beats release URL and builds native + HTTPS fallback.
  const StoreTarget appstore = ResolveStoreTarget(
      "appstore", "macos", "6448123456", "", "", "https://apps.apple.com/app/id9999999999");
  EXPECT_TRUE(appstore.valid);
  EXPECT_EQ(appstore.native_url, std::string("macappstore://apps.apple.com/app/id6448123456"));
  EXPECT_EQ(appstore.fallback_url, std::string("https://apps.apple.com/app/id6448123456"));

  const StoreTarget msstore = ResolveStoreTarget("msstore", "windows", "9NBLGGH4NNS1", "", "", "");
  EXPECT_TRUE(msstore.valid);
  EXPECT_EQ(msstore.native_url, std::string("ms-windows-store://pdp/?productid=9NBLGGH4NNS1"));
  EXPECT_EQ(msstore.fallback_url, std::string("https://apps.microsoft.com/detail/9NBLGGH4NNS1"));

  const StoreTarget testflight =
      ResolveStoreTarget("testflight", "macos", "", "https://testflight.apple.com/join/AbCdEf12", "", "");
  EXPECT_TRUE(testflight.valid);
  EXPECT_EQ(testflight.native_url, std::string("itms-beta://testflight.apple.com/join/AbCdEf12"));
  EXPECT_EQ(testflight.fallback_url, std::string("https://testflight.apple.com/join/AbCdEf12"));

  // Invalid host config does not fall back to index URL.
  const StoreTarget bad_host = ResolveStoreTarget(
      "appstore", "macos", "not-digits", "", "", "https://apps.apple.com/app/id6448123456");
  EXPECT_FALSE(bad_host.valid);

  // Untrusted schemes, hosts, and cross-store URLs are rejected.
  EXPECT_FALSE(ResolveStoreTarget("appstore", "macos", "", "javascript:alert(1)", "", "").valid);
  EXPECT_FALSE(ResolveStoreTarget("appstore", "macos", "", "file:///etc/passwd", "", "").valid);
  EXPECT_FALSE(ResolveStoreTarget("appstore", "macos", "", "https://evil.example/app/id123", "", "").valid);
  EXPECT_FALSE(ResolveStoreTarget("appstore", "macos", "", "http://apps.apple.com/app/id123", "", "").valid);
  EXPECT_FALSE(ResolveStoreTarget("appstore", "macos", "", "https://apps.microsoft.com/detail/9NBLGGH4NNS1", "", "").valid);
  EXPECT_FALSE(ResolveStoreTarget("msstore", "windows", "", "https://apps.apple.com/app/id123", "", "").valid);
  EXPECT_FALSE(ResolveStoreTarget("testflight", "macos", "", "https://apps.apple.com/app/id123", "", "").valid);
}

DAZZLE_TEST(updater_store_flow_opens_native_with_https_fallback_and_blocks_self_update) {
  ResetUpdater();
  Updater& updater = Updater::GetInstance();
  updater.SetSource("test-fake");
  updater.SetPublicKey("");  // Store builds do not need a signing public key.
  updater.SetChannel("beta");
  updater.SetDistribution("testflight");
  updater.SetStoreUrl("https://testflight.apple.com/join/AbCdEf12");

  // Even if a source erroneously attaches standalone package fields, Updater strips them.
  FakeUpdateSource& fake = FakeSource();
  fake.ok = true;
  fake.found = true;
  fake.release = Release{};
  fake.release.version = "2.0.0-beta.1";
  fake.release.release_notes = "TestFlight beta notes";
  fake.release.download_url = "https://example.com/standalone.zip";
  fake.release.signature = "c2ln";
  fake.release.format = "zip";
  fake.release.size = 12345;

  EXPECT_TRUE(updater.CheckForUpdates());
  EXPECT_EQ(fake.last_query.channel, std::string("beta"));
  EXPECT_EQ(fake.last_query.distribution, std::string("testflight"));
  EXPECT_TRUE(updater.IsUpdateAvailable());
  EXPECT_EQ(updater.GetUpdateAction(), std::string("open-store"));
  EXPECT_EQ(updater.GetUpdateChannel(), std::string("beta"));
  EXPECT_EQ(updater.GetUpdateDistribution(), std::string("testflight"));
  EXPECT_EQ(updater.GetUpdateSize(), static_cast<int64_t>(0));
  EXPECT_EQ(updater.GetUpdateStoreUrl(), std::string("https://testflight.apple.com/join/AbCdEf12"));

  // Self-update actions are blocked on store updates.
  EXPECT_FALSE(updater.DownloadUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("no-update"));
  EXPECT_FALSE(updater.InstallUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("no-update"));

  // Native URI fails -> automatically falls back to official HTTPS URL.
  std::vector<std::string> attempted;
  SetExternalUrlOpenerForTesting([&attempted](const std::string& url, std::string* err,
                                              std::string* code) {
    attempted.push_back(url);
    if (url.rfind("itms-beta://", 0) == 0) {
      *err = "TestFlight not installed";
      *code = "store-open";
      return false;
    }
    return true;
  });
  EXPECT_TRUE(updater.OpenUpdateStore());
  EXPECT_FALSE(updater.IsUpdateDownloaded());
  EXPECT_EQ(attempted.back(), std::string("https://testflight.apple.com/join/AbCdEf12"));
  if (attempted.size() == 2) {
    EXPECT_EQ(attempted[0], std::string("itms-beta://testflight.apple.com/join/AbCdEf12"));
  }

  // Invalid target fails with invalid-store-target and never invokes opener.
  attempted.clear();
  updater.SetStoreUrl("https://evil.example.com/join/AbCdEf12");
  EXPECT_FALSE(updater.OpenUpdateStore());
  EXPECT_EQ(updater.GetErrorCode(), std::string("invalid-store-target"));
  EXPECT_EQ(attempted.size(), static_cast<size_t>(0));

  // Missing target fails with invalid-store-target.
  updater.SetStoreUrl("");
  EXPECT_FALSE(updater.OpenUpdateStore());
  EXPECT_EQ(updater.GetErrorCode(), std::string("invalid-store-target"));

  // Both native and fallback failing returns store-open.
  updater.SetStoreUrl("https://testflight.apple.com/join/AbCdEf12");
  SetExternalUrlOpenerForTesting([](const std::string&, std::string* err, std::string* code) {
    *err = "cannot launch";
    *code = "store-open";
    return false;
  });
  EXPECT_FALSE(updater.OpenUpdateStore());
  EXPECT_EQ(updater.GetErrorCode(), std::string("store-open"));

  ResetUpdater();
}

DAZZLE_TEST(updater_rejects_invalid_channel_distribution_and_empty_standalone_release) {
  ResetUpdater();
  Updater& updater = Updater::GetInstance();
  updater.SetSource("test-fake");

  updater.SetChannel("nightly");
  EXPECT_FALSE(updater.CheckForUpdates());
  EXPECT_EQ(updater.GetErrorCode(), std::string("invalid-channel"));
  updater.SetChannel("");

  updater.SetDistribution("flatpak");
  EXPECT_FALSE(updater.CheckForUpdates());
  EXPECT_EQ(updater.GetErrorCode(), std::string("invalid-distribution"));
  updater.SetDistribution("");

  // Standalone source returning a release with no installer is rejected.
  FakeUpdateSource& fake = FakeSource();
  fake.ok = true;
  fake.found = true;
  fake.release = Release{};
  fake.release.version = "2.0.0";
  EXPECT_FALSE(updater.CheckForUpdates());
  EXPECT_EQ(updater.GetErrorCode(), std::string("invalid-index"));
  EXPECT_FALSE(updater.IsUpdateAvailable());

  // Standalone release cannot call OpenUpdateStore().
  fake.release.download_url = "https://example.com/app.zip";
  fake.release.signature = "c2ln";
  fake.release.format = "zip";
  EXPECT_TRUE(updater.CheckForUpdates());
  EXPECT_EQ(fake.last_query.supported_formats, dazzle_updater::SystemSupportedInstallFormats());
  EXPECT_EQ(updater.GetUpdateAction(), std::string("install"));
  EXPECT_FALSE(updater.OpenUpdateStore());
  EXPECT_EQ(updater.GetErrorCode(), std::string("no-update"));

  ResetUpdater();
}

DAZZLE_TEST(installer_independently_rejects_unsupported_format) {
  if (!dazzle_updater::SystemSupportsInstall()) {
    return;
  }
  const std::string dir = dazzle_updater::DownloadDirectory();
  EXPECT_FALSE(dir.empty());
  const std::string dummy = dir + "/dazzle-unsupported-format-test.bin";
  {
    std::ofstream out(dummy, std::ios::binary | std::ios::trunc);
    out << "not an installer";
  }
  std::string error;
  std::string error_code;
  const bool installed = dazzle_updater::InstallDownloadedUpdate(
      dummy, "unsupported-test-format", "", &error, &error_code);
  std::remove(dummy.c_str());
  EXPECT_FALSE(installed);
  EXPECT_EQ(error_code, std::string("installer"));
  EXPECT_FALSE(error.empty());
}
