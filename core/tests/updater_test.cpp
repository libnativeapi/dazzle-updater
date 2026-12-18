#include "test_support.h"

#include "../src/ed25519.h"
#include "../src/foundation/system.h"
#include "../src/release_index_source.h"
#include "../src/store_target.h"
#include "../src/update_cache.h"
#include "../src/update_source.h"
#include "../src/updater.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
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

// RFC 8032, section 7.1, test 1: the empty message.
const char* const kPublicKey = "11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=";
// RFC 8032, section 7.1, test 2: the one-byte message "r" (0x72).
const char* const kPublicKey2 = "PUAXw+hDiVqStwqnTRt+vJyYLM8uxJaMwM1V8Sr0Zgw=";
const char* const kSignature2 =
    "kqAJqfDUyrhyDoILX2QlQKKye1QWUD+Ps3YiI+vbadoIWsHkPhWZbkWPNhPQ8R2MOHsurrQwKu6wDSkWErsMAA==";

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
  dazzle_updater::SetUpdateCacheOverridesForTesting({});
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

class ScopedTempDir {
 public:
  explicit ScopedTempDir(const std::string& label) {
    static int seq = 0;
    path_ = std::filesystem::temp_directory_path() /
            ("dazzle-updater-test-" + label + "-" + std::to_string(++seq));
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
    std::filesystem::create_directories(path_, ec);
  }
  ~ScopedTempDir() {
    dazzle_updater::SetUpdateCacheOverridesForTesting({});
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  std::string str() const { return path_.u8string(); }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

bool WriteBytes(const std::string& path, const std::string& content) {
  std::ofstream out(std::filesystem::u8path(path), std::ios::binary | std::ios::trunc);
  if (!out) {
    return false;
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  return out.good();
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

DAZZLE_TEST(cache_isolates_by_app_identity_and_target_asset) {
  ScopedTempDir temp("cache-isolation");

  dazzle_updater::AssetCacheDescriptor app_a;
  app_a.app_identity = "bundle:com.example.app-a";
  app_a.version = "2.0.0";
  app_a.channel = "stable";
  app_a.distribution = "standalone";
  app_a.platform = "macos";
  app_a.arch = "arm64";
  app_a.format = "zip";
  app_a.download_url = "https://cdn.example.com/update.zip";
  app_a.signature = kSignature2;
  app_a.file_name = "update.zip";

  dazzle_updater::AssetCacheDescriptor app_b = app_a;
  app_b.app_identity = "bundle:com.example.app-b";

  dazzle_updater::AssetCacheDescriptor app_a_beta = app_a;
  app_a_beta.channel = "beta";
  app_a_beta.version = "2.1.0-beta.1";

  const auto paths_a = dazzle_updater::ComputeAssetCachePaths(temp.str(), app_a);
  const auto paths_b = dazzle_updater::ComputeAssetCachePaths(temp.str(), app_b);
  const auto paths_a_beta = dazzle_updater::ComputeAssetCachePaths(temp.str(), app_a_beta);

  // Two apps downloading the exact same package filename get separate app directories and locks.
  EXPECT_TRUE(paths_a.app_dir != paths_b.app_dir);
  EXPECT_TRUE(paths_a.app_lock_path != paths_b.app_lock_path);
  EXPECT_TRUE(paths_a.package_path != paths_b.package_path);

  // Same app downloading two assets with the same filename gets separate asset directories.
  EXPECT_EQ(paths_a.app_dir, paths_a_beta.app_dir);
  EXPECT_TRUE(paths_a.asset_key != paths_a_beta.asset_key);
  EXPECT_TRUE(paths_a.package_path != paths_a_beta.package_path);
}

DAZZLE_TEST(pre_install_verification_rejects_missing_tampered_and_target_mismatch) {
  if (!dazzle_updater::SystemSupportsDownload() || !dazzle_updater::SystemSupportsInstall()) {
    return;
  }
  ResetUpdater();
  ScopedTempDir temp("pre-install-verify");
  const std::string target_a = (temp.path() / "AppA.target").u8string();
  const std::string target_b = (temp.path() / "AppB.target").u8string();
  EXPECT_TRUE(WriteBytes(target_a, "app-a"));
  EXPECT_TRUE(WriteBytes(target_b, "app-b"));

  std::string current_identity = "exe:" + target_a;
  std::string current_target = target_a;
  std::string last_staged_path;
  int install_calls = 0;

  dazzle_updater::UpdateCacheOverrides overrides;
  overrides.base_directory = [&temp]() { return temp.str(); };
  overrides.app_identity = [&current_identity]() { return current_identity; };
  overrides.install_target = [&current_target]() { return current_target; };
  overrides.download = [&last_staged_path](const std::string&, const std::string& dest,
                                           const dazzle_updater::HttpProgress& progress) {
    dazzle_updater::HttpResult r;
    if (!WriteBytes(dest, "r")) {
      r.ok = false;
      r.error = "write failed";
      r.error_code = "permission";
      return r;
    }
    if (progress) {
      progress(1, 1);
    }
    last_staged_path = dest;
    r.ok = true;
    r.status_code = 200;
    return r;
  };
  overrides.install = [&install_calls](const std::string&, const std::string&, const std::string&,
                                       std::string*, std::string*) {
    ++install_calls;
    return true;
  };
  dazzle_updater::SetUpdateCacheOverridesForTesting(overrides);

  Updater& updater = Updater::GetInstance();
  updater.SetSource("test-fake");
  updater.SetCurrentVersion("1.0.0");
  updater.SetPublicKey(kPublicKey2);

  FakeUpdateSource& fake = FakeSource();
  fake.ok = true;
  fake.found = true;
  fake.release = Release{};
  fake.release.version = "2.0.0";
  fake.release.download_url = "https://cdn.example.com/update.zip";
  fake.release.signature = kSignature2;
  fake.release.format = "zip";
  fake.release.size = 1;

  auto stage_fresh = [&]() {
    current_identity = "exe:" + target_a;
    current_target = target_a;
    updater.SetPublicKey(kPublicKey2);
    EXPECT_TRUE(updater.CheckForUpdates());
    EXPECT_TRUE(updater.DownloadUpdate());
    EXPECT_TRUE(updater.IsUpdateDownloaded());
  };

  // Compute where the verified package lands for assertions/tampering.
  auto staged_package_path = [&]() {
    const std::string suffix = ".part";
    return last_staged_path.substr(0, last_staged_path.size() - suffix.size());
  };

  // 1. Happy path: staged package is intact and target matches -> installer invoked once.
  stage_fresh();
  EXPECT_TRUE(updater.InstallUpdate());
  EXPECT_EQ(install_calls, 1);

  // 2. Missing package before handoff -> package-missing, installer NOT invoked.
  stage_fresh();
  {
    std::error_code ec;
    std::filesystem::remove(std::filesystem::u8path(staged_package_path()), ec);
  }
  install_calls = 0;
  EXPECT_FALSE(updater.InstallUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("package-missing"));
  EXPECT_EQ(install_calls, 0);
  EXPECT_FALSE(updater.IsUpdateDownloaded());

  // 3. Package tampered on disk before handoff -> signature, installer NOT invoked.
  stage_fresh();
  EXPECT_TRUE(WriteBytes(staged_package_path(), "X"));
  install_calls = 0;
  EXPECT_FALSE(updater.InstallUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("signature"));
  EXPECT_EQ(install_calls, 0);
  EXPECT_FALSE(updater.IsUpdateDownloaded());

  // 4. Target path changed after download -> target-mismatch, installer NOT invoked.
  stage_fresh();
  current_target = target_b;
  install_calls = 0;
  EXPECT_FALSE(updater.InstallUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("target-mismatch"));
  EXPECT_EQ(install_calls, 0);
  EXPECT_FALSE(updater.IsUpdateDownloaded());

  // 5. staged.json metadata tampered -> target-mismatch, installer NOT invoked.
  stage_fresh();
  {
    const std::filesystem::path meta =
        std::filesystem::u8path(staged_package_path()).parent_path() / "staged.json";
    EXPECT_TRUE(WriteBytes(meta.u8string(), R"({"schema":1,"appIdentity":"other"})"));
  }
  install_calls = 0;
  EXPECT_FALSE(updater.InstallUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("target-mismatch"));
  EXPECT_EQ(install_calls, 0);

  // 6. Signing public key changed after download -> signature, installer NOT invoked.
  stage_fresh();
  updater.SetPublicKey(kPublicKey);
  install_calls = 0;
  EXPECT_FALSE(updater.InstallUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("signature"));
  EXPECT_EQ(install_calls, 0);

  ResetUpdater();
}

DAZZLE_TEST(download_cancel_contention_and_in_use_asset_protection) {
  if (!dazzle_updater::SystemSupportsDownload() || !dazzle_updater::SystemSupportsInstall()) {
    return;
  }
  ResetUpdater();
  ScopedTempDir temp("lock-and-prune");
  const std::string target_a = (temp.path() / "AppA.target").u8string();
  EXPECT_TRUE(WriteBytes(target_a, "app-a"));

  bool cancel_next = false;
  int download_calls = 0;
  int install_calls = 0;

  dazzle_updater::UpdateCacheOverrides overrides;
  overrides.base_directory = [&temp]() { return temp.str(); };
  overrides.app_identity = [&target_a]() { return "exe:" + target_a; };
  overrides.install_target = [&target_a]() { return target_a; };
  overrides.download = [&cancel_next, &download_calls](
                           const std::string&, const std::string& dest,
                           const dazzle_updater::HttpProgress& progress) {
    ++download_calls;
    dazzle_updater::HttpResult r;
    WriteBytes(dest, "partial");
    if (cancel_next) {
      Updater::GetInstance().CancelDownload();
      if (progress && !progress(1, 2)) {
        r.ok = false;
        r.error = "download cancelled";
        r.error_code = "cancelled";
        return r;
      }
    }
    WriteBytes(dest, "r");
    if (progress) {
      progress(1, 1);
    }
    r.ok = true;
    r.status_code = 200;
    return r;
  };
  overrides.install = [&install_calls](const std::string&, const std::string&, const std::string&,
                                       std::string*, std::string*) {
    ++install_calls;
    return true;
  };
  dazzle_updater::SetUpdateCacheOverridesForTesting(overrides);

  Updater& updater = Updater::GetInstance();
  updater.SetSource("test-fake");
  updater.SetCurrentVersion("1.0.0");
  updater.SetPublicKey(kPublicKey2);

  FakeUpdateSource& fake = FakeSource();
  fake.ok = true;
  fake.found = true;
  fake.release = Release{};
  fake.release.version = "2.0.0";
  fake.release.download_url = "https://cdn.example.com/update.zip";
  fake.release.signature = kSignature2;
  fake.release.format = "zip";
  fake.release.size = 1;

  // 1. Cancel removes .part, releases app lock, and lets an immediate retry succeed.
  EXPECT_TRUE(updater.CheckForUpdates());
  cancel_next = true;
  EXPECT_FALSE(updater.DownloadUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("cancelled"));
  cancel_next = false;
  EXPECT_TRUE(updater.DownloadUpdate());
  EXPECT_TRUE(updater.IsUpdateDownloaded());

  // 2. Exclusive app lock contention blocks InstallUpdate() with "busy" without clearing state.
  dazzle_updater::AssetCacheDescriptor desc;
  desc.app_identity = "exe:" + target_a;
  desc.version = "2.0.0";
  desc.channel = "stable";
  desc.distribution = "standalone";
  desc.platform = dazzle_updater::SystemName();
  desc.arch = dazzle_updater::SystemArch();
  desc.format = "zip";
  desc.download_url = "https://cdn.example.com/update.zip";
  desc.signature = kSignature2;
  desc.file_name = "update.zip";
  const auto paths = dazzle_updater::ComputeAssetCachePaths(temp.str(), desc);
  {
    std::unique_ptr<dazzle_updater::FileLock> external_lock;
    EXPECT_EQ(dazzle_updater::TryAcquireFileLock(paths.app_lock_path, true, &external_lock),
              dazzle_updater::FileLockStatus::kAcquired);
    EXPECT_FALSE(updater.InstallUpdate());
    EXPECT_EQ(updater.GetErrorCode(), std::string("busy"));
    EXPECT_EQ(install_calls, 0);
    EXPECT_TRUE(updater.IsUpdateDownloaded());
  }
  // Once released, InstallUpdate() succeeds.
  EXPECT_TRUE(updater.InstallUpdate());
  EXPECT_EQ(install_calls, 1);

  // 3. Exclusive app lock contention blocks DownloadUpdate() with "busy" before any HTTP transfer.
  EXPECT_TRUE(updater.CheckForUpdates());
  download_calls = 0;
  {
    std::unique_ptr<dazzle_updater::FileLock> external_lock;
    EXPECT_EQ(dazzle_updater::TryAcquireFileLock(paths.app_lock_path, true, &external_lock),
              dazzle_updater::FileLockStatus::kAcquired);
    EXPECT_FALSE(updater.DownloadUpdate());
    EXPECT_EQ(updater.GetErrorCode(), std::string("busy"));
    EXPECT_EQ(download_calls, 0);
  }
  EXPECT_TRUE(updater.DownloadUpdate());
  EXPECT_EQ(download_calls, 1);

  ResetUpdater();
}
