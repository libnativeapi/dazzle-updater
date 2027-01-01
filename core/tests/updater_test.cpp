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
  dazzle_updater::ResetLastInstallStateForTesting();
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
                                           const dazzle_updater::HttpProgress& progress,
                                           const dazzle_updater::HttpRequestOptions&) {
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
    r.bytes_transferred = 1;
    r.file_size = 1;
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
                           const dazzle_updater::HttpProgress& progress,
                           const dazzle_updater::HttpRequestOptions&) {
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
    r.bytes_transferred = 1;
    r.file_size = 1;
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

DAZZLE_TEST(http_content_range_and_validator_parsing) {
  int64_t start = 0;
  int64_t end = 0;
  int64_t total = 0;
  EXPECT_TRUE(dazzle_updater::ParseContentRange("bytes 100-199/500", &start, &end, &total));
  EXPECT_EQ(start, static_cast<int64_t>(100));
  EXPECT_EQ(end, static_cast<int64_t>(199));
  EXPECT_EQ(total, static_cast<int64_t>(500));

  EXPECT_TRUE(dazzle_updater::ParseContentRange("BYTES 0-0/*", &start, &end, &total));
  EXPECT_EQ(start, static_cast<int64_t>(0));
  EXPECT_EQ(end, static_cast<int64_t>(0));
  EXPECT_EQ(total, static_cast<int64_t>(0));

  EXPECT_FALSE(dazzle_updater::ParseContentRange("bytes */500", &start, &end, &total));
  EXPECT_FALSE(dazzle_updater::ParseContentRange("bytes 200-100/500", &start, &end, &total));
  EXPECT_FALSE(dazzle_updater::ParseContentRange("bytes 0-500/500", &start, &end, &total));
  EXPECT_FALSE(dazzle_updater::ParseContentRange("items 0-10/20", &start, &end, &total));

  EXPECT_TRUE(dazzle_updater::AcceptRangesHasBytes("bytes"));
  EXPECT_TRUE(dazzle_updater::AcceptRangesHasBytes("none, BYTES"));
  EXPECT_FALSE(dazzle_updater::AcceptRangesHasBytes("none"));
  EXPECT_FALSE(dazzle_updater::AcceptRangesHasBytes(""));

  EXPECT_TRUE(dazzle_updater::IsStrongETag("\"abc123\""));
  EXPECT_FALSE(dazzle_updater::IsStrongETag("W/\"abc123\""));
  EXPECT_FALSE(dazzle_updater::IsStrongETag("abc123"));
  EXPECT_FALSE(dazzle_updater::IsStrongETag(""));
}

DAZZLE_TEST(download_resumes_206_recovers_416_200_and_enforces_retry_policy) {
  if (!dazzle_updater::SystemSupportsDownload()) {
    return;
  }
  ResetUpdater();
  ScopedTempDir temp("resumable-download");
  const std::string target = (temp.path() / "App.target").u8string();
  EXPECT_TRUE(WriteBytes(target, "app"));

  // RFC 8032 test 3 (2-byte message 0xaf 0x82) lets us test a real 1+1 byte split & resume.
  const std::string pub3 = "11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=";
  (void)pub3;
  // Use RFC 8032 test 3 key/sig or test 2 with 0+1 / simulated multi-byte? Even better:
  // use a real Monocypher Ed25519 key pair in-test? Wait: RFC 8032 test 2 is 1 byte ("r"),
  // and we can also test RFC 8032 test 2 for 416/200/404/signature and test 3 (2 bytes) for 206!
  // RFC 8032 section 7.1, test 3:
  //   pk = fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025
  //   msg = af82
  //   sig = 6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac
  //         18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a
  const std::string kPub3 = "/FHNjmIYoaONpH7QAjDwWAgW7RO6MwOsXeuRFUiQgCU=";
  const std::string kSig3 =
      "YpHWV97sJAJIJ+acOr4BowzlSKKEdDpEXjaA19taw6wY/5tTjRbykK5n92CYTcZZSnwV6XFu0o3AJ77O6h7ECg==";
  const std::string kPayload3("\xaf\x82", 2);

  Updater& updater = Updater::GetInstance();
  updater.SetSource("test-fake");
  updater.SetCurrentVersion("1.0.0");
  updater.SetPublicKey(kPub3);

  FakeUpdateSource& fake = FakeSource();
  fake.ok = true;
  fake.found = true;
  fake.release = Release{};
  fake.release.version = "2.0.0";
  fake.release.download_url = "https://cdn.example.com/pkg.zip";
  fake.release.signature = kSig3;
  fake.release.format = "zip";
  fake.release.size = 2;

  // 1. 206 resume: attempt 1 transfers byte 0 then drops; attempt 2 sends Range: bytes=1- + If-Range.
  {
    int calls = 0;
    int64_t second_resume_from = -1;
    std::string second_if_range;
    dazzle_updater::UpdateCacheOverrides overrides;
    overrides.base_directory = [&temp]() { return temp.str(); };
    overrides.app_identity = [&target]() { return "exe:" + target; };
    overrides.install_target = [&target]() { return target; };
    overrides.max_download_retries = 3;
    overrides.retry_base_delay_ms = 0;
    overrides.download = [&](const std::string&, const std::string& dest,
                             const dazzle_updater::HttpProgress& progress,
                             const dazzle_updater::HttpRequestOptions& opts) {
      ++calls;
      dazzle_updater::HttpResult r;
      r.accept_ranges_bytes = true;
      r.etag = "\"etag-v1\"";
      r.total_size = 2;
      if (calls == 1) {
        EXPECT_EQ(opts.resume_from, static_cast<int64_t>(0));
        WriteBytes(dest, kPayload3.substr(0, 1));
        if (progress) progress(1, 2);
        r.ok = false;
        r.status_code = 200;
        r.bytes_transferred = 1;
        r.file_size = 1;
        r.truncated_transfer = true;
        r.error = "connection reset";
        r.error_code = "network";
        return r;
      }
      second_resume_from = opts.resume_from;
      second_if_range = opts.if_range;
      std::ofstream out(std::filesystem::u8path(dest), std::ios::binary | std::ios::app);
      out.write(kPayload3.data() + 1, 1);
      out.flush();
      if (progress) progress(2, 2);
      r.ok = true;
      r.status_code = 206;
      r.resumed = true;
      r.bytes_transferred = 1;
      r.file_size = 2;
      return r;
    };
    dazzle_updater::SetUpdateCacheOverridesForTesting(overrides);

    EXPECT_TRUE(updater.CheckForUpdates());
    EXPECT_TRUE(updater.DownloadUpdate());
    EXPECT_EQ(calls, 2);
    EXPECT_EQ(second_resume_from, static_cast<int64_t>(1));
    EXPECT_EQ(second_if_range, std::string("\"etag-v1\""));
    const auto stats = dazzle_updater::GetLastDownloadTransferStatsForTesting();
    EXPECT_TRUE(stats.resumed);
    EXPECT_EQ(stats.bytes_transferred, static_cast<int64_t>(2));
    EXPECT_EQ(stats.attempts, 2);
  }

  // 2. 416 Range Not Satisfiable clears stale .part and restarts cleanly from byte 0.
  {
    int calls = 0;
    std::vector<int64_t> offsets;
    dazzle_updater::AssetCacheDescriptor desc;
    desc.app_identity = "exe:" + target;
    desc.version = "2.0.0";
    desc.channel = "stable";
    desc.distribution = "standalone";
    desc.platform = dazzle_updater::SystemName();
    desc.arch = dazzle_updater::SystemArch();
    desc.format = "zip";
    desc.download_url = "https://cdn.example.com/pkg.zip";
    desc.signature = kSig3;
    desc.file_name = "pkg.zip";
    const auto paths = dazzle_updater::ComputeAssetCachePaths(temp.str(), desc);
    std::string dir_err;
    EXPECT_TRUE(dazzle_updater::EnsureAssetCacheDirectories(paths, &dir_err));
    EXPECT_TRUE(WriteBytes(paths.part_path, "oversized-stale-bytes"));
    dazzle_updater::PartialDownloadMetadata stale_meta;
    stale_meta.url = desc.download_url;
    stale_meta.signature = kSig3;
    stale_meta.etag = "\"etag-old\"";
    stale_meta.accept_ranges_bytes = true;
    stale_meta.total_size = 0;
    stale_meta.updated_at_epoch_sec = dazzle_updater::CurrentEpochSeconds();
    EXPECT_TRUE(dazzle_updater::WritePartialDownloadMetadata(paths.part_meta_path, stale_meta));

    dazzle_updater::UpdateCacheOverrides overrides;
    overrides.base_directory = [&temp]() { return temp.str(); };
    overrides.app_identity = [&target]() { return "exe:" + target; };
    overrides.install_target = [&target]() { return target; };
    overrides.max_download_retries = 2;
    overrides.retry_base_delay_ms = 0;
    overrides.download = [&](const std::string&, const std::string& dest,
                             const dazzle_updater::HttpProgress& progress,
                             const dazzle_updater::HttpRequestOptions& opts) {
      ++calls;
      offsets.push_back(opts.resume_from);
      dazzle_updater::HttpResult r;
      if (calls == 1) {
        r.ok = false;
        r.status_code = 416;
        r.error = "HTTP 416";
        r.error_code = "network";
        return r;
      }
      WriteBytes(dest, kPayload3);
      if (progress) progress(2, 2);
      r.ok = true;
      r.status_code = 200;
      r.bytes_transferred = 2;
      r.file_size = 2;
      return r;
    };
    dazzle_updater::SetUpdateCacheOverridesForTesting(overrides);

    EXPECT_TRUE(updater.CheckForUpdates());
    EXPECT_TRUE(updater.DownloadUpdate());
    EXPECT_EQ(calls, 2);
    EXPECT_EQ(offsets.size(), static_cast<size_t>(2));
    EXPECT_TRUE(offsets[0] > 0);
    EXPECT_EQ(offsets[1], static_cast<int64_t>(0));
  }

  // 3. Permanent HTTP 404 and signature failure must NOT retry; transient 503 retries boundedly.
  {
    int calls = 0;
    dazzle_updater::UpdateCacheOverrides overrides;
    overrides.base_directory = [&temp]() { return temp.str(); };
    overrides.app_identity = [&target]() { return "exe:" + target; };
    overrides.install_target = [&target]() { return target; };
    overrides.max_download_retries = 2;
    overrides.retry_base_delay_ms = 0;
    overrides.download = [&](const std::string&, const std::string&, const dazzle_updater::HttpProgress&,
                             const dazzle_updater::HttpRequestOptions&) {
      ++calls;
      dazzle_updater::HttpResult r;
      r.ok = false;
      r.status_code = 404;
      r.error = "HTTP 404";
      r.error_code = "network";
      return r;
    };
    dazzle_updater::SetUpdateCacheOverridesForTesting(overrides);
    EXPECT_TRUE(updater.CheckForUpdates());
    EXPECT_FALSE(updater.DownloadUpdate());
    EXPECT_EQ(calls, 1);  // permanent 404: zero retries

    // Signature failure: zero retries.
    calls = 0;
    overrides.download = [&](const std::string&, const std::string& dest,
                             const dazzle_updater::HttpProgress&,
                             const dazzle_updater::HttpRequestOptions&) {
      ++calls;
      WriteBytes(dest, "XX");
      dazzle_updater::HttpResult r;
      r.ok = true;
      r.status_code = 200;
      r.bytes_transferred = 2;
      r.file_size = 2;
      return r;
    };
    dazzle_updater::SetUpdateCacheOverridesForTesting(overrides);
    EXPECT_TRUE(updater.CheckForUpdates());
    EXPECT_FALSE(updater.DownloadUpdate());
    EXPECT_EQ(updater.GetErrorCode(), std::string("signature"));
    EXPECT_EQ(calls, 1);

    // Transient 503: 1 initial + 2 retries = 3 calls.
    calls = 0;
    overrides.download = [&](const std::string&, const std::string&, const dazzle_updater::HttpProgress&,
                             const dazzle_updater::HttpRequestOptions&) {
      ++calls;
      dazzle_updater::HttpResult r;
      r.ok = false;
      r.status_code = 503;
      r.error = "HTTP 503";
      r.error_code = "network";
      return r;
    };
    dazzle_updater::SetUpdateCacheOverridesForTesting(overrides);
    EXPECT_TRUE(updater.CheckForUpdates());
    EXPECT_FALSE(updater.DownloadUpdate());
    EXPECT_EQ(updater.GetErrorCode(), std::string("network"));
    EXPECT_EQ(calls, 3);
  }

  // 4. Unknown Content-Length still reports received bytes while GetDownloadProgress() == -1.0.
  {
    double observed_progress = 0.0;
    int64_t observed_bytes = 0;
    fake.release.size = 0;
    dazzle_updater::UpdateCacheOverrides overrides;
    overrides.base_directory = [&temp]() { return temp.str(); };
    overrides.app_identity = [&target]() { return "exe:" + target; };
    overrides.install_target = [&target]() { return target; };
    overrides.retry_base_delay_ms = 0;
    overrides.download = [&](const std::string&, const std::string& dest,
                             const dazzle_updater::HttpProgress& progress,
                             const dazzle_updater::HttpRequestOptions&) {
      WriteBytes(dest, kPayload3);
      if (progress) {
        progress(2, 0);  // unknown total length
      }
      observed_progress = updater.GetDownloadProgress();
      observed_bytes = updater.GetDownloadedBytes();
      dazzle_updater::HttpResult r;
      r.ok = true;
      r.status_code = 200;
      r.bytes_transferred = 2;
      r.file_size = 2;
      return r;
    };
    dazzle_updater::SetUpdateCacheOverridesForTesting(overrides);

    EXPECT_TRUE(updater.CheckForUpdates());
    EXPECT_TRUE(updater.DownloadUpdate());
    EXPECT_EQ(observed_progress, -1.0);
    EXPECT_EQ(observed_bytes, static_cast<int64_t>(2));
    EXPECT_EQ(updater.GetDownloadedBytes(), static_cast<int64_t>(2));
  }

  ResetUpdater();
}

DAZZLE_TEST(download_disk_space_precheck_and_expired_partial_cleanup) {
  if (!dazzle_updater::SystemSupportsDownload()) {
    return;
  }
  ResetUpdater();
  ScopedTempDir temp("disk-and-ttl");
  const std::string target = (temp.path() / "App.target").u8string();
  EXPECT_TRUE(WriteBytes(target, "app"));

  // 1. Disk space pre-check fails before any network call.
  int download_calls = 0;
  dazzle_updater::UpdateCacheOverrides overrides;
  overrides.base_directory = [&temp]() { return temp.str(); };
  overrides.app_identity = [&target]() { return "exe:" + target; };
  overrides.install_target = [&target]() { return target; };
  overrides.available_disk_space = [](const std::string&) { return static_cast<int64_t>(1024); };
  overrides.download = [&](const std::string&, const std::string&, const dazzle_updater::HttpProgress&,
                           const dazzle_updater::HttpRequestOptions&) {
    ++download_calls;
    return dazzle_updater::HttpResult{};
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
  fake.release.download_url = "https://cdn.example.com/big.zip";
  fake.release.signature = kSignature2;
  fake.release.format = "zip";
  fake.release.size = 50 * 1024 * 1024;

  EXPECT_TRUE(updater.CheckForUpdates());
  EXPECT_FALSE(updater.DownloadUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("disk-space"));
  EXPECT_EQ(download_calls, 0);

  // 2. Expired partial files are pruned while fresh partial files are preserved.
  const int64_t now_epoch = 2000000000;
  overrides.now_epoch_seconds = [now_epoch]() { return now_epoch; };
  dazzle_updater::SetUpdateCacheOverridesForTesting(overrides);

  const std::filesystem::path app_dir = temp.path() / "apps" / "ttl-app";
  const std::filesystem::path expired_dir = app_dir / "assets" / "expired_asset";
  const std::filesystem::path fresh_dir = app_dir / "assets" / "fresh_asset";
  std::error_code ec;
  std::filesystem::create_directories(expired_dir, ec);
  std::filesystem::create_directories(fresh_dir, ec);

  EXPECT_TRUE(WriteBytes((expired_dir / "pkg.zip.part").u8string(), "old-bytes"));
  dazzle_updater::PartialDownloadMetadata expired_meta;
  expired_meta.url = "https://cdn.example.com/old.zip";
  expired_meta.signature = "sig";
  expired_meta.etag = "\"old\"";
  expired_meta.accept_ranges_bytes = true;
  expired_meta.updated_at_epoch_sec = now_epoch - 1000;
  EXPECT_TRUE(dazzle_updater::WritePartialDownloadMetadata(
      (expired_dir / "pkg.zip.part.meta").u8string(), expired_meta));

  EXPECT_TRUE(WriteBytes((fresh_dir / "pkg.zip.part").u8string(), "fresh-bytes"));
  dazzle_updater::PartialDownloadMetadata fresh_meta = expired_meta;
  fresh_meta.updated_at_epoch_sec = now_epoch - 10;
  EXPECT_TRUE(dazzle_updater::WritePartialDownloadMetadata(
      (fresh_dir / "pkg.zip.part.meta").u8string(), fresh_meta));

  dazzle_updater::PruneExpiredPartialFiles(app_dir.u8string(), "", /*max_age_seconds=*/300);
  EXPECT_FALSE(std::filesystem::exists(expired_dir));
  EXPECT_TRUE(std::filesystem::is_regular_file(fresh_dir / "pkg.zip.part"));
  EXPECT_TRUE(std::filesystem::is_regular_file(fresh_dir / "pkg.zip.part.meta"));

  ResetUpdater();
}

DAZZLE_TEST(automatic_store_request_rejects_pinned_channel_or_distribution_conflicts) {
  EXPECT_TRUE(BuildReleaseIndexRequestUrl("https://example.com/?distribution=standalone",
                                         "beta", "appstore", true).empty());
  EXPECT_TRUE(BuildReleaseIndexRequestUrl("https://example.com/?channel=stable",
                                         "dev", "testflight", true).empty());
  EXPECT_TRUE(BuildReleaseIndexRequestUrl("https://example.com/?distribution=appstore&distribution=testflight",
                                         "dev", "appstore", true).empty());
  EXPECT_EQ(BuildReleaseIndexRequestUrl("https://example.com/?a=1&channel=beta#notes",
                                       "beta", "appstore", true),
            std::string("https://example.com/?a=1&channel=beta&distribution=appstore#notes"));
}

DAZZLE_TEST(install_handoff_verification_covers_all_states_and_consumes_once) {
  if (!dazzle_updater::SystemSupportsDownload() || !dazzle_updater::SystemSupportsInstall()) {
    return;
  }
  ResetUpdater();
  ScopedTempDir temp("install-handoff-states");
  const std::string target_a = (temp.path() / "AppA.target").u8string();
  EXPECT_TRUE(WriteBytes(target_a, "app-a"));

  bool installer_should_succeed = true;
  std::string installer_err_code = "permission";
  std::string installer_err_msg = "UAC prompt cancelled";
  std::string last_part_path;

  dazzle_updater::UpdateCacheOverrides overrides;
  overrides.base_directory = [&temp]() { return temp.str(); };
  overrides.app_identity = [&target_a]() { return "exe:" + target_a; };
  overrides.install_target = [&target_a]() { return target_a; };
  overrides.download = [&last_part_path](const std::string&, const std::string& dest,
                                         const dazzle_updater::HttpProgress& progress,
                                         const dazzle_updater::HttpRequestOptions&) {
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
    last_part_path = dest;
    r.ok = true;
    r.status_code = 200;
    r.bytes_transferred = 1;
    r.file_size = 1;
    return r;
  };
  overrides.install = [&](const std::string&, const std::string&, const std::string&,
                          std::string* err, std::string* code) {
    if (!installer_should_succeed) {
      if (err != nullptr) *err = installer_err_msg;
      if (code != nullptr) *code = installer_err_code;
      return false;
    }
    return true;
  };
  dazzle_updater::SetUpdateCacheOverridesForTesting(overrides);

  const auto app_paths = dazzle_updater::ComputeAppCachePaths(temp.str(), "exe:" + target_a);
  Updater& updater = Updater::GetInstance();
  updater.SetSource("test-fake");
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

  auto stage_and_install = [&](const std::string& from_ver, const std::string& target_ver) {
    dazzle_updater::ResetLastInstallStateForTesting();
    updater.SetCurrentVersion(from_ver);
    fake.release.version = target_ver;
    EXPECT_TRUE(updater.CheckForUpdates());
    EXPECT_TRUE(updater.DownloadUpdate());
    return updater.InstallUpdate();
  };

  // 1. Fresh launch with no prior handoff returns "none".
  updater.SetCurrentVersion("1.0.0");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("none"));
  EXPECT_EQ(updater.GetLastInstallStatus(), std::string("none"));
  EXPECT_EQ(updater.GetLastInstallFromVersion(), std::string(""));
  EXPECT_EQ(updater.GetLastInstallTargetVersion(), std::string(""));
  EXPECT_EQ(updater.GetLastInstallErrorCode(), std::string(""));
  EXPECT_EQ(updater.GetLastInstallErrorMessage(), std::string(""));

  // 2. Successful InstallUpdate() keeps blocking return=true, writes "pending", and
  //    same-process VerifyLastInstall() returns "pending" without deleting the record.
  installer_should_succeed = true;
  EXPECT_TRUE(stage_and_install("1.0.0", "2.0.0"));
  EXPECT_EQ(updater.GetLastInstallStatus(), std::string("pending"));
  EXPECT_EQ(updater.GetLastInstallFromVersion(), std::string("1.0.0"));
  EXPECT_EQ(updater.GetLastInstallTargetVersion(), std::string("2.0.0"));
  EXPECT_EQ(updater.GetLastInstallErrorCode(), std::string(""));
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("pending"));
  EXPECT_TRUE(std::filesystem::is_regular_file(
      std::filesystem::u8path(app_paths.install_handoff_path)));

  // 3. Next launch at target version "2.0.0" -> "confirmed", repeated in-process call
  //    returns cached "confirmed", and launch #3 returns "none" (consumed once).
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("2.0.0");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("confirmed"));
  EXPECT_EQ(updater.GetLastInstallStatus(), std::string("confirmed"));
  EXPECT_EQ(updater.GetLastInstallFromVersion(), std::string("1.0.0"));
  EXPECT_EQ(updater.GetLastInstallTargetVersion(), std::string("2.0.0"));
  EXPECT_EQ(updater.GetLastInstallErrorCode(), std::string(""));
  EXPECT_EQ(updater.GetLastInstallErrorMessage(), std::string(""));
  EXPECT_FALSE(std::filesystem::exists(std::filesystem::u8path(app_paths.install_handoff_path)));
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("confirmed"));

  dazzle_updater::ResetLastInstallStateForTesting();
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("none"));
  EXPECT_EQ(updater.GetLastInstallFromVersion(), std::string(""));
  EXPECT_EQ(updater.GetLastInstallTargetVersion(), std::string(""));

  // 4. Next launch at a higher version ("2.1.0") also confirms the install.
  EXPECT_TRUE(stage_and_install("1.0.0", "2.0.0"));
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("2.1.0");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("confirmed"));

  // 5. Old-version relaunch ("1.0.0"), intermediate version ("1.5.0"), and unparseable
  //    version ("not-a-version") MUST report "unknown" (never "confirmed") and consume once.
  for (const std::string& relaunch_ver :
       std::vector<std::string>{"1.0.0", "1.5.0", "not-a-version"}) {
    EXPECT_TRUE(stage_and_install("1.0.0", "2.0.0"));
    dazzle_updater::ResetLastInstallStateForTesting();
    updater.SetCurrentVersion(relaunch_ver);
    EXPECT_EQ(updater.VerifyLastInstall(), std::string("unknown"));
    EXPECT_EQ(updater.GetLastInstallStatus(), std::string("unknown"));
    EXPECT_EQ(updater.GetLastInstallFromVersion(), std::string("1.0.0"));
    EXPECT_EQ(updater.GetLastInstallTargetVersion(), std::string("2.0.0"));
    EXPECT_EQ(updater.GetLastInstallErrorCode(), std::string(""));
    EXPECT_FALSE(
        std::filesystem::exists(std::filesystem::u8path(app_paths.install_handoff_path)));

    dazzle_updater::ResetLastInstallStateForTesting();
    EXPECT_EQ(updater.VerifyLastInstall(), std::string("none"));
  }

  // 6. Platform installer failure returns false, records "handoff-failed" with error code
  //    and message, verifies once on next launch, then returns "none" on launch #3.
  installer_should_succeed = false;
  installer_err_code = "permission";
  installer_err_msg = "UAC prompt cancelled";
  EXPECT_FALSE(stage_and_install("1.0.0", "2.0.0"));
  EXPECT_EQ(updater.GetErrorCode(), std::string("permission"));
  EXPECT_EQ(updater.GetLastInstallStatus(), std::string("handoff-failed"));
  EXPECT_EQ(updater.GetLastInstallErrorCode(), std::string("permission"));
  EXPECT_EQ(updater.GetLastInstallErrorMessage(), std::string("UAC prompt cancelled"));
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("handoff-failed"));
  EXPECT_TRUE(std::filesystem::is_regular_file(
      std::filesystem::u8path(app_paths.install_handoff_path)));

  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("1.0.0");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("handoff-failed"));
  EXPECT_EQ(updater.GetLastInstallFromVersion(), std::string("1.0.0"));
  EXPECT_EQ(updater.GetLastInstallTargetVersion(), std::string("2.0.0"));
  EXPECT_EQ(updater.GetLastInstallErrorCode(), std::string("permission"));
  EXPECT_EQ(updater.GetLastInstallErrorMessage(), std::string("UAC prompt cancelled"));

  dazzle_updater::ResetLastInstallStateForTesting();
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("none"));

  // 7. Pre-install verification failure (missing package) also persists "handoff-failed".
  installer_should_succeed = true;
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("1.0.0");
  fake.release.version = "2.0.0";
  EXPECT_TRUE(updater.CheckForUpdates());
  EXPECT_TRUE(updater.DownloadUpdate());
  {
    const std::string suffix = ".part";
    const std::string pkg = last_part_path.substr(0, last_part_path.size() - suffix.size());
    std::error_code ec;
    std::filesystem::remove(std::filesystem::u8path(pkg), ec);
  }
  EXPECT_FALSE(updater.InstallUpdate());
  EXPECT_EQ(updater.GetErrorCode(), std::string("package-missing"));

  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("1.0.0");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("handoff-failed"));
  EXPECT_EQ(updater.GetLastInstallErrorCode(), std::string("package-missing"));
  dazzle_updater::ResetLastInstallStateForTesting();
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("none"));

  ResetUpdater();
}

DAZZLE_TEST(install_handoff_verification_handles_build_numbers_and_per_app_isolation) {
  if (!dazzle_updater::SystemSupportsDownload() || !dazzle_updater::SystemSupportsInstall()) {
    return;
  }
  ResetUpdater();
  ScopedTempDir temp("install-handoff-builds-and-isolation");
  const std::string target_a = (temp.path() / "AppA.target").u8string();
  const std::string target_b = (temp.path() / "AppB.target").u8string();
  EXPECT_TRUE(WriteBytes(target_a, "app-a"));
  EXPECT_TRUE(WriteBytes(target_b, "app-b"));

  std::string active_target = target_a;
  bool installer_should_succeed = true;

  dazzle_updater::UpdateCacheOverrides overrides;
  overrides.base_directory = [&temp]() { return temp.str(); };
  overrides.app_identity = [&active_target]() { return "exe:" + active_target; };
  overrides.install_target = [&active_target]() { return active_target; };
  overrides.download = [](const std::string&, const std::string& dest,
                          const dazzle_updater::HttpProgress& progress,
                          const dazzle_updater::HttpRequestOptions&) {
    dazzle_updater::HttpResult r;
    WriteBytes(dest, "r");
    if (progress) progress(1, 1);
    r.ok = true;
    r.status_code = 200;
    r.bytes_transferred = 1;
    r.file_size = 1;
    return r;
  };
  overrides.install = [&installer_should_succeed](const std::string&, const std::string&,
                                                  const std::string&, std::string* err,
                                                  std::string* code) {
    if (!installer_should_succeed) {
      if (err != nullptr) *err = "installer failed";
      if (code != nullptr) *code = "installer";
      return false;
    }
    return true;
  };
  dazzle_updater::SetUpdateCacheOverridesForTesting(overrides);

  Updater& updater = Updater::GetInstance();
  updater.SetSource("test-fake");
  updater.SetPublicKey(kPublicKey2);

  FakeUpdateSource& fake = FakeSource();
  fake.ok = true;
  fake.found = true;
  fake.release = Release{};
  fake.release.download_url = "https://cdn.example.com/update.zip";
  fake.release.signature = kSignature2;
  fake.release.format = "zip";
  fake.release.size = 1;

  auto handoff = [&](const std::string& target_path, const std::string& from_ver,
                     const std::string& target_ver) {
    active_target = target_path;
    dazzle_updater::ResetLastInstallStateForTesting();
    updater.SetCurrentVersion(from_ver);
    fake.release.version = target_ver;
    EXPECT_TRUE(updater.CheckForUpdates());
    EXPECT_TRUE(updater.DownloadUpdate());
    return updater.InstallUpdate();
  };

  // 1. Build-only target (1.0.0+25 -> 1.0.0+26): old build or missing build MUST be "unknown",
  //    exact target build and newer build MUST be "confirmed".
  installer_should_succeed = true;
  EXPECT_TRUE(handoff(target_a, "1.0.0+25", "1.0.0+26"));
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("1.0.0+25");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("unknown"));

  EXPECT_TRUE(handoff(target_a, "1.0.0+25", "1.0.0+26"));
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("1.0.0");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("unknown"));

  EXPECT_TRUE(handoff(target_a, "1.0.0+25", "1.0.0+26"));
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("1.0.0+26");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("confirmed"));

  EXPECT_TRUE(handoff(target_a, "1.0.0+25", "1.0.0+26"));
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("1.0.0+27");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("confirmed"));

  // Non-numeric build-only target (1.0.0+aaa -> 1.0.0+bbb): requires exact match.
  EXPECT_TRUE(handoff(target_a, "1.0.0+aaa", "1.0.0+bbb"));
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("1.0.0+aaa");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("unknown"));

  EXPECT_TRUE(handoff(target_a, "1.0.0+aaa", "1.0.0+bbb"));
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("1.0.0+bbb");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("confirmed"));

  // Cross-version upgrade with build metadata on target (1.0.0 -> 2.0.0+10): marketing
  // version 2.0.0 confirms installation.
  EXPECT_TRUE(handoff(target_a, "1.0.0", "2.0.0+10"));
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("2.0.0");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("confirmed"));

  // 2. Per-app isolation: App A and App B maintain independent handoff records.
  installer_should_succeed = true;
  EXPECT_TRUE(handoff(target_a, "1.0.0", "2.0.0"));

  // App B sees "none" and does not disturb App A's pending record.
  active_target = target_b;
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("2.0.0");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("none"));

  // App B records a handoff failure for 1.0.0 -> 3.0.0.
  installer_should_succeed = false;
  EXPECT_FALSE(handoff(target_b, "1.0.0", "3.0.0"));

  // App A still verifies its own 1.0.0 -> 2.0.0 record as "confirmed".
  active_target = target_a;
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("2.0.0");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("confirmed"));
  EXPECT_EQ(updater.GetLastInstallTargetVersion(), std::string("2.0.0"));

  // App B still verifies its own 1.0.0 -> 3.0.0 record as "handoff-failed".
  active_target = target_b;
  dazzle_updater::ResetLastInstallStateForTesting();
  updater.SetCurrentVersion("1.0.0");
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("handoff-failed"));
  EXPECT_EQ(updater.GetLastInstallTargetVersion(), std::string("3.0.0"));
  EXPECT_EQ(updater.GetLastInstallErrorCode(), std::string("installer"));

  // Subsequent launches of both apps return "none".
  active_target = target_a;
  dazzle_updater::ResetLastInstallStateForTesting();
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("none"));

  active_target = target_b;
  dazzle_updater::ResetLastInstallStateForTesting();
  EXPECT_EQ(updater.VerifyLastInstall(), std::string("none"));

  ResetUpdater();
}
