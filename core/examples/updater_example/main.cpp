// Walks through one update: check, and either download/verify/install (standalone) or
// report/open the store page (appstore, msstore, testflight).
//
// Usage:
//   updater_example <release-index-url> [public-key] [current-version]
//                   [--channel stable|beta|dev]
//                   [--distribution standalone|appstore|msstore|testflight]
//                   [--store-app-id <id>] [--store-url <url>]
//                   [--accept-language <tag>] [--current-version <ver>]
//                   [--verify-last-install] [--install] [--open-store]
//   updater_example --verify-last-install [--current-version <ver>]
//
// The current version defaults to the platform's own (on macOS the main bundle's
// CFBundleShortVersionString), so this program can run from inside an application
// bundle and install the update it finds there. Without arguments it prints its usage
// and exits without running verification, which is what the install helper's relaunch does.
#include <dazzle_updater.h>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

void PrintError(const dazzle_updater::Updater& updater, const char* action) {
  std::cerr << action << " failed: " << updater.GetErrorCode() << ": "
            << updater.GetErrorMessage() << "\n";
}

bool TakeOption(const std::vector<std::string>& args, size_t* index, const char* flag,
                std::string* out) {
  if (args[*index] != flag || *index + 1 >= args.size()) {
    return false;
  }
  *out = args[*index + 1];
  *index += 1;
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> raw(argv + 1, argv + argc);
  std::vector<std::string> positional;
  bool install = false;
  bool open_store = false;
  bool verify_last_install = false;
  std::string channel;
  std::string distribution;
  std::string store_app_id;
  std::string store_url;
  std::string accept_language;
  std::string current_version_flag;

  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] == "--install") {
      install = true;
    } else if (raw[i] == "--open-store") {
      open_store = true;
    } else if (raw[i] == "--verify-last-install") {
      verify_last_install = true;
    } else if (TakeOption(raw, &i, "--channel", &channel) ||
               TakeOption(raw, &i, "--distribution", &distribution) ||
               TakeOption(raw, &i, "--store-app-id", &store_app_id) ||
               TakeOption(raw, &i, "--store-url", &store_url) ||
               TakeOption(raw, &i, "--accept-language", &accept_language) ||
               TakeOption(raw, &i, "--current-version", &current_version_flag)) {
      continue;
    } else {
      positional.push_back(raw[i]);
    }
  }

  if (positional.empty() && !verify_last_install) {
    // `make examples` and install-helper relaunches invoke this program without arguments;
    // print usage and exit without touching the persisted install handoff record.
    std::cerr << "usage: updater_example <release-index-url> [public-key] [current-version] "
                 "[--channel stable|beta|dev] "
                 "[--distribution standalone|appstore|msstore|testflight] "
                 "[--store-app-id <id>] [--store-url <url>] "
                 "[--accept-language <tag>] [--current-version <ver>] "
                 "[--verify-last-install] [--install] [--open-store]\n"
                 "       updater_example --verify-last-install [--current-version <ver>]\n";
    return 0;
  }

  dazzle_updater::Updater& updater = dazzle_updater::Updater::GetInstance();
  if (!current_version_flag.empty()) {
    updater.SetCurrentVersion(current_version_flag);
  } else if (positional.size() > 2 && !positional[2].empty()) {
    updater.SetCurrentVersion(positional[2]);
  }

  if (verify_last_install) {
    const std::string status = updater.VerifyLastInstall();
    std::cout << "current version:      " << updater.GetCurrentVersion() << "\n";
    std::cout << "last install status:  " << status << "\n";
    if (!updater.GetLastInstallFromVersion().empty()) {
      std::cout << "last install from:    " << updater.GetLastInstallFromVersion() << "\n";
    }
    if (!updater.GetLastInstallTargetVersion().empty()) {
      std::cout << "last install target:  " << updater.GetLastInstallTargetVersion() << "\n";
    }
    if (!updater.GetLastInstallErrorCode().empty() ||
        !updater.GetLastInstallErrorMessage().empty()) {
      std::cout << "last install error:   " << updater.GetLastInstallErrorCode() << ": "
                << updater.GetLastInstallErrorMessage() << "\n";
    }
    if (positional.empty()) {
      return 0;
    }
  }

  auto& source = dazzle_updater::ReleaseIndexSource::GetInstance();
  source.SetUrl(positional[0]);
  if (!accept_language.empty()) {
    source.SetAcceptLanguage(accept_language);
  }

  if (positional.size() > 1 && !positional[1].empty()) {
    updater.SetPublicKey(positional[1]);
  }
  if (!channel.empty()) {
    updater.SetChannel(channel);
  }
  if (!distribution.empty()) {
    updater.SetDistribution(distribution);
  }
  if (!store_app_id.empty()) {
    updater.SetStoreAppId(store_app_id);
  }
  if (!store_url.empty()) {
    updater.SetStoreUrl(store_url);
  }

  std::cout << "source:          " << updater.GetSource() << "\n";
  std::cout << "channel:         " << updater.GetChannel() << "\n";
  std::cout << "distribution:    " << updater.GetDistribution() << "\n";
  std::cout << "current version: " << updater.GetCurrentVersion() << "\n";

  if (!updater.CheckForUpdates()) {
    PrintError(updater, "check");
    return 1;
  }
  if (!updater.IsUpdateAvailable()) {
    std::cout << "up to date\n";
    return 0;
  }

  std::cout << "update:          " << updater.GetUpdateDisplayVersion() << " ("
            << updater.GetUpdateVersion() << ", action=" << updater.GetUpdateAction()
            << ", channel=" << updater.GetUpdateChannel()
            << ", distribution=" << updater.GetUpdateDistribution() << ", "
            << updater.GetUpdateSize() << " bytes)\n";
  if (!updater.GetUpdateReleaseNotes().empty()) {
    std::cout << "release notes:\n" << updater.GetUpdateReleaseNotes() << "\n";
  }
  if (!updater.GetUpdateReleaseNotesUrl().empty()) {
    std::cout << "release notes url: " << updater.GetUpdateReleaseNotesUrl() << "\n";
  }

  if (updater.GetUpdateAction() == "open-store") {
    std::cout << "store url:       " << updater.GetUpdateStoreUrl() << "\n";
    if (!open_store) {
      std::cout << "store update available; pass --open-store to open it\n";
      return 0;
    }
    if (!updater.OpenUpdateStore()) {
      PrintError(updater, "open-store");
      return 1;
    }
    std::cout << "store page opened\n";
    return 0;
  }

  if (!updater.DownloadUpdate()) {
    PrintError(updater, "download");
    return 1;
  }
  std::cout << "downloaded and signature verified\n";

  if (!install) {
    std::cout << "pass --install to install it\n";
    return 0;
  }
  if (!updater.InstallUpdate()) {
    PrintError(updater, "install");
    return 1;
  }
  std::cout << "installer started; this process must now exit\n";
  return 0;
}
