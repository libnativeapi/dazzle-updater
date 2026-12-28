#include "test_support.h"

#include "../src/foundation/system.h"
#include "../src/updater_ui_content.h"
#include "../src/updater_ui_state.h"
#include "../src/updater_ui_strings.h"

#include <string>
#include <vector>

// What each state puts on screen: the window it belongs to, its wording, its buttons and
// its controls. Pure functions, so specs/updater-ui.md's tables are checked directly,
// without a thread or a window.

using dazzle_updater::internal::BuildContent;
using dazzle_updater::internal::ContentInput;
using dazzle_updater::internal::Format;
using dazzle_updater::internal::FormatBytes;
using dazzle_updater::internal::UiContent;
using dazzle_updater::internal::UiErrorStep;
using dazzle_updater::internal::UiState;
using dazzle_updater::internal::UiStrings;
using dazzle_updater::internal::UiStringsFor;
using dazzle_updater::internal::UiWindow;

namespace {

const UiStrings& English() { return UiStringsFor({"en"}); }
const UiStrings& Chinese() { return UiStringsFor({"zh-Hans-CN"}); }

ContentInput Input(UiState state) {
  ContentInput input;
  input.strings = &English();
  input.state = state;
  input.app_name = "Test App";
  input.current_version = "1.0.0";
  input.update_version = "1.2.3";
  input.update_display_version = "1.2.3";
  return input;
}

UiContent Content(UiState state) { return BuildContent(Input(state)); }

std::vector<std::string> Buttons(const UiContent& content) {
  std::vector<std::string> labels;
  for (const dazzle_updater::internal::UiButton& button : content.buttons) {
    labels.push_back(button.label);
  }
  return labels;
}

}  // namespace

DAZZLE_TEST(updater_ui_content_puts_every_state_in_its_window) {
  struct Expectation {
    UiState state;
    UiWindow window;
    const char* title;
  };
  const Expectation expectations[] = {
      {UiState::kChecking, UiWindow::kUpdateStatus, "Software Update"},
      {UiState::kAvailable, UiWindow::kUpdateAvailable, "Test App Update"},
      {UiState::kDownloaded, UiWindow::kUpdateAvailable, "Test App Update"},
      {UiState::kDownloading, UiWindow::kUpdateStatus, "Test App Update"},
      {UiState::kReady, UiWindow::kUpdateStatus, "Test App Update"},
      {UiState::kInstalling, UiWindow::kUpdateStatus, "Test App Update"},
      {UiState::kUpToDate, UiWindow::kUpdateStatus, "Software Update"},
      {UiState::kError, UiWindow::kUpdateStatus, "Software Update"},
      {UiState::kPermission, UiWindow::kUpdatePermission, "Software Update"},
  };
  for (const Expectation& expectation : expectations) {
    const UiContent content = BuildContent(Input(expectation.state));
    EXPECT_EQ(static_cast<int>(content.state), static_cast<int>(expectation.state));
    EXPECT_EQ(static_cast<int>(content.window), static_cast<int>(expectation.window));
    EXPECT_EQ(content.window_title, std::string(expectation.title));
  }
}

DAZZLE_TEST(updater_ui_content_gives_every_state_its_buttons) {
  EXPECT_EQ(Buttons(Content(UiState::kChecking)), (std::vector<std::string>{"Cancel"}));
  EXPECT_EQ(Buttons(Content(UiState::kAvailable)),
            (std::vector<std::string>{"Skip This Version", "Later", "Install Update"}));
  EXPECT_EQ(Buttons(Content(UiState::kDownloaded)),
            (std::vector<std::string>{"Skip This Version", "Later", "Install and Relaunch"}));
  EXPECT_EQ(Buttons(Content(UiState::kDownloading)), (std::vector<std::string>{"Cancel"}));
  EXPECT_EQ(Buttons(Content(UiState::kReady)),
            (std::vector<std::string>{"Later", "Install and Relaunch"}));
  EXPECT_EQ(Buttons(Content(UiState::kInstalling)).size(), static_cast<size_t>(0));
  EXPECT_EQ(Buttons(Content(UiState::kUpToDate)), (std::vector<std::string>{"OK"}));
  EXPECT_EQ(Buttons(Content(UiState::kError)), (std::vector<std::string>{"OK"}));
  EXPECT_EQ(Buttons(Content(UiState::kPermission)),
            (std::vector<std::string>{"Don’t Check", "Check Automatically"}));

  // The default button is the one the return key presses.
  const UiContent available = Content(UiState::kAvailable);
  const UiContent up_to_date = Content(UiState::kUpToDate);
  const UiContent permission = Content(UiState::kPermission);
  const UiContent checking = Content(UiState::kChecking);
  EXPECT_TRUE(available.buttons[2].is_default);
  EXPECT_FALSE(available.buttons[0].is_default);
  EXPECT_TRUE(up_to_date.buttons[0].is_default);
  EXPECT_TRUE(permission.buttons[1].is_default);
  EXPECT_FALSE(checking.buttons[0].is_default);
}

DAZZLE_TEST(updater_ui_content_installing_has_no_way_out) {
  const UiContent content = Content(UiState::kInstalling);
  EXPECT_FALSE(content.closable);
  EXPECT_EQ(content.heading, "Installing…");
  EXPECT_TRUE(content.progress.visible);
  EXPECT_FALSE(content.progress.determinate);
}

DAZZLE_TEST(updater_ui_content_states_that_can_be_closed_say_so) {
  EXPECT_TRUE(Content(UiState::kChecking).closable);
  EXPECT_TRUE(Content(UiState::kAvailable).closable);
  EXPECT_TRUE(Content(UiState::kReady).closable);
  EXPECT_TRUE(Content(UiState::kUpToDate).closable);
  EXPECT_TRUE(Content(UiState::kError).closable);
  EXPECT_TRUE(Content(UiState::kPermission).closable);
}

DAZZLE_TEST(updater_ui_content_shows_the_progress_only_when_the_size_is_known) {
  ContentInput downloading = Input(UiState::kDownloading);
  UiContent content = BuildContent(downloading);
  EXPECT_TRUE(content.progress.visible);
  EXPECT_FALSE(content.progress.determinate);  // no size: an indeterminate bar
  EXPECT_EQ(content.progress.status_text, "");

  downloading.update_size = 46000000;
  downloading.progress = 0.5;
  content = BuildContent(downloading);
  EXPECT_TRUE(content.progress.determinate);
  EXPECT_EQ(content.progress.fraction, 0.5);
  EXPECT_EQ(content.progress.status_text, "23.0 MB of 46.0 MB");

  // -1.0 is GetDownloadProgress()'s "the total size is unknown".
  downloading.progress = -1.0;
  content = BuildContent(downloading);
  EXPECT_FALSE(content.progress.determinate);
  EXPECT_EQ(content.progress.status_text, "");

  // Ready's bar is full, and the states without a bar have none.
  const UiContent ready = Content(UiState::kReady);
  EXPECT_TRUE(ready.progress.visible);
  EXPECT_TRUE(ready.progress.determinate);
  EXPECT_EQ(ready.progress.fraction, 1.0);
  EXPECT_FALSE(Content(UiState::kUpToDate).progress.visible);
  EXPECT_FALSE(Content(UiState::kError).progress.visible);
  EXPECT_FALSE(Content(UiState::kAvailable).progress.visible);

  // Unknown total size with received bytes reports the received byte count.
  ContentInput unknown_with_bytes = Input(UiState::kDownloading);
  unknown_with_bytes.update_size = 0;
  unknown_with_bytes.progress = -1.0;
  unknown_with_bytes.downloaded_bytes = 512000;
  const UiContent unknown_content = BuildContent(unknown_with_bytes);
  EXPECT_TRUE(unknown_content.progress.visible);
  EXPECT_FALSE(unknown_content.progress.determinate);
  EXPECT_EQ(unknown_content.progress.status_text, std::string("512 KB downloaded"));
}

DAZZLE_TEST(updater_ui_content_shows_the_notes_box_only_when_there_are_notes) {
  ContentInput input = Input(UiState::kAvailable);
  input.release_notes = "# Fixes\n";
  UiContent content = BuildContent(input);
  EXPECT_EQ(content.notes_markdown, "# Fixes\n");
  EXPECT_TRUE(content.resizable);
  EXPECT_EQ(content.notes_link_label, "");

  // Empty notes with a page to read them on: a link instead of a box, and no resizing.
  input.release_notes = "  \n ";
  input.release_notes_url = "https://example.com/notes";
  content = BuildContent(input);
  EXPECT_TRUE(content.notes_markdown.empty());
  EXPECT_EQ(content.notes_url, "https://example.com/notes");
  EXPECT_EQ(content.notes_link_label, "View Release Notes");
  EXPECT_FALSE(content.resizable);

  // Neither: no box, no link, no resizing.
  input.release_notes_url.clear();
  content = BuildContent(input);
  EXPECT_EQ(content.notes_link_label, "");
  EXPECT_EQ(content.notes_url, "");
  EXPECT_FALSE(content.resizable);
}

DAZZLE_TEST(updater_ui_content_shows_the_checkbox_only_where_it_belongs) {
  ContentInput input = Input(UiState::kAvailable);
  EXPECT_FALSE(BuildContent(input).checkbox.visible);

  input.show_automatic_downloads = true;
  input.automatic_downloads_checked = true;
  UiContent content = BuildContent(input);
  EXPECT_TRUE(content.checkbox.visible);
  EXPECT_TRUE(content.checkbox.checked);
  EXPECT_EQ(content.checkbox.label, "Automatically download and install future updates");

  // The permission prompt words its own check box, and starts unchecked.
  ContentInput permission = Input(UiState::kPermission);
  permission.show_automatic_downloads = true;
  content = BuildContent(permission);
  EXPECT_TRUE(content.checkbox.visible);
  EXPECT_FALSE(content.checkbox.checked);
  EXPECT_EQ(content.checkbox.label, "Automatically download and install updates");

  // No other state has one, even when the application allows automatic downloads.
  for (const UiState state : {UiState::kChecking, UiState::kDownloading, UiState::kReady,
                              UiState::kInstalling, UiState::kUpToDate, UiState::kError}) {
    ContentInput other = Input(state);
    other.show_automatic_downloads = true;
    EXPECT_FALSE(BuildContent(other).checkbox.visible);
  }
}

DAZZLE_TEST(updater_ui_content_names_the_error_and_explains_it_by_code) {
  struct Expectation {
    const char* code;
    const char* text;
  };
  const Expectation expectations[] = {
      {"network",
       "Couldn’t connect to the update server. Check your internet connection and try again."},
      {"invalid-index",
       "The update information isn’t in the expected format. Try again later, or contact the "
       "developer."},
      {"unsupported-format",
       "The available update uses a package format that isn’t supported on this system. Try again "
       "later, or contact the developer."},
      {"signature",
       "The update isn’t signed correctly, so it wasn’t installed. Try again later, or contact the "
       "developer."},
      {"package-missing",
       "The downloaded update package is no longer available. Check for updates and download it "
       "again."},
      {"target-mismatch",
       "The application location or identity changed after the update was downloaded. Check for "
       "updates and try again."},
      {"disk-space",
       "There isn’t enough free disk space to download the update. Free up some space and try "
       "again."},
      {"installer", "The installer couldn’t be started. Try again later."},
      // Anything the spec's table does not list reads as an unknown error.
      {"busy", "An unknown error occurred. Try again later."},
      {"cancelled", "An unknown error occurred. Try again later."},
      {"unsupported-platform", "An unknown error occurred. Try again later."},
  };
  for (const Expectation& expectation : expectations) {
    ContentInput input = Input(UiState::kError);
    input.error_code = expectation.code;
    const UiContent content = BuildContent(input);
    EXPECT_EQ(content.detail, std::string(expectation.text));
  }
}

DAZZLE_TEST(updater_ui_content_install_recovery_matches_the_platform) {
  ContentInput error = Input(UiState::kError);
  const bool mac = dazzle_updater::SystemName() == "macos";
  error.error_code = "permission";
  EXPECT_EQ(BuildContent(error).detail,
            mac ? "Test App can’t be replaced. Allow Test App to modify apps in System Settings › "
                  "Privacy & Security › App Management, or use an account that can."
                : "You don’t have permission to replace Test App. Try again with an account that "
                  "can write to the installation folder.");
  error.error_code = "app-location";
  EXPECT_EQ(BuildContent(error).detail,
            mac ? "Test App is running from a read-only or temporary location and can’t be updated "
                  "there. Move it to the Applications folder, open it from there and try again."
                : "Run Test App from a permanent, writable installation folder and try again.");
}

DAZZLE_TEST(updater_ui_content_names_the_error_after_the_step_that_failed) {
  ContentInput input = Input(UiState::kError);
  input.error_code = "network";

  input.error_step = UiErrorStep::kCheck;
  EXPECT_EQ(BuildContent(input).heading, "An error occurred while checking for updates.");
  input.error_step = UiErrorStep::kDownload;
  EXPECT_EQ(BuildContent(input).heading, "An error occurred while downloading the update.");
  input.error_step = UiErrorStep::kInstall;
  EXPECT_EQ(BuildContent(input).heading, "An error occurred while installing the update.");
}

DAZZLE_TEST(updater_ui_content_keeps_the_raw_error_message_for_a_bug_report) {
  ContentInput input = Input(UiState::kError);
  input.error_code = "signature";
  input.error_message = "signature mismatch";
  EXPECT_EQ(BuildContent(input).error_message, "signature mismatch");
}

DAZZLE_TEST(updater_ui_content_words_the_windows_in_simplified_chinese) {
  ContentInput input = Input(UiState::kAvailable);
  input.strings = &Chinese();
  input.release_notes = "# 修复\n";
  const UiContent content = BuildContent(input);
  EXPECT_EQ(content.window_title, "Test App 更新");
  EXPECT_EQ(content.heading, "Test App 有新版本可用");
  EXPECT_EQ(content.detail, "最新版本 1.2.3，当前版本 1.0.0。");
  EXPECT_EQ(content.buttons[0].label, "跳过此版本");
  EXPECT_EQ(content.buttons[1].label, "以后再说");
  EXPECT_EQ(content.buttons[2].label, "安装更新");

  input.state = UiState::kDownloaded;
  const UiContent downloaded = BuildContent(input);
  EXPECT_EQ(downloaded.heading, "Test App 更新已下载");
  EXPECT_EQ(downloaded.detail, "现在安装版本 1.2.3 并重新启动应用吗？");

  ContentInput downloading = Input(UiState::kDownloading);
  downloading.strings = &Chinese();
  downloading.update_size = 46000000;
  downloading.progress = 0.5;
  EXPECT_EQ(BuildContent(downloading).progress.status_text, "已下载 23.0 MB / 46.0 MB");

  ContentInput error = Input(UiState::kError);
  error.strings = &Chinese();
  error.error_code = "permission";
  const bool mac = dazzle_updater::SystemName() == "macos";
  EXPECT_EQ(BuildContent(error).detail,
            mac ? "没有权限替换 Test App。请在\"系统设置 → 隐私与安全性 → App 管理\"中允许 Test App 修改应用，"
                  "或以有权限的账户运行。"
                : "没有权限替换 Test App。请使用有权写入安装目录的账户重试。");
  error.error_code = "app-location";
  EXPECT_EQ(BuildContent(error).detail,
            mac ? "Test App 正在从只读或临时位置运行，无法原地更新。请将它移到\"应用程序\"文件夹，从那里重新打开后再试。"
                : "请从可写的非临时安装目录运行 Test App，然后重试。");

  ContentInput permission = Input(UiState::kPermission);
  permission.strings = &Chinese();
  permission.show_automatic_downloads = true;
  const UiContent permission_content = BuildContent(permission);
  EXPECT_EQ(permission_content.window_title, "软件更新");
  EXPECT_EQ(permission_content.heading, "要自动检查更新吗？");
  EXPECT_EQ(permission_content.buttons[0].label, "不检查");
  EXPECT_EQ(permission_content.buttons[1].label, "自动检查");
  EXPECT_EQ(permission_content.checkbox.label, "自动下载并安装更新");
}

DAZZLE_TEST(updater_ui_strings_follow_the_system_language) {
  // The first language the windows are worded in wins.
  EXPECT_EQ(std::string(UiStringsFor({"zh-Hans-CN"}).ok), "好");
  EXPECT_EQ(std::string(UiStringsFor({"zh-CN"}).ok), "好");
  EXPECT_EQ(std::string(UiStringsFor({"fr", "zh-Hans"}).ok), "好");
  EXPECT_EQ(std::string(UiStringsFor({"en-US"}).ok), "OK");
  EXPECT_EQ(std::string(UiStringsFor({"fr", "de"}).ok), "OK");
  EXPECT_EQ(std::string(UiStringsFor({}).ok), "OK");
  // Traditional Chinese is not worded for: English rather than Simplified wording.
  EXPECT_EQ(std::string(UiStringsFor({"zh-Hant-TW"}).ok), "OK");
  EXPECT_EQ(std::string(UiStringsFor({"zh-HK"}).ok), "OK");
}

DAZZLE_TEST(updater_ui_strings_replace_every_placeholder) {
  EXPECT_EQ(Format("{0} {1} has been downloaded. Relaunch {0}?", {"Firefox", "1.2.3"}),
            "Firefox 1.2.3 has been downloaded. Relaunch Firefox?");
  // A placeholder with no value is left alone, so a mistake in the table is visible.
  EXPECT_EQ(Format("{0} and {1}", {"a"}), "a and {1}");
  EXPECT_EQ(Format("no placeholders", {"a"}), "no placeholders");
}

DAZZLE_TEST(updater_ui_format_bytes_matches_the_windows) {
  EXPECT_EQ(FormatBytes(0), "0 KB");
  EXPECT_EQ(FormatBytes(999), "1 KB");
  EXPECT_EQ(FormatBytes(512000), "512 KB");
  EXPECT_EQ(FormatBytes(12300000), "12.3 MB");
  EXPECT_EQ(FormatBytes(46000000), "46.0 MB");
  EXPECT_EQ(FormatBytes(1250000000), "1.25 GB");
  EXPECT_EQ(FormatBytes(-1), "0 KB");
}

DAZZLE_TEST(updater_ui_content_words_store_distributions_and_hides_auto_download) {
  struct Case {
    const char* distribution;
    const char* english_button;
    const char* chinese_button;
  };
  const Case cases[] = {
      {"appstore", "Update in App Store", "前往 App Store 更新"},
      {"msstore", "Update in Microsoft Store", "前往 Microsoft Store 更新"},
      {"testflight", "View in TestFlight", "在 TestFlight 中查看"},
  };
  for (const Case& item : cases) {
    ContentInput en = Input(UiState::kAvailable);
    en.update_action = "open-store";
    en.update_distribution = item.distribution;
    // Store releases can differ only in their build numbers.
    en.current_version = "1.0.0+25";
    en.update_version = "1.0.0+26";
    en.update_display_version = en.update_version;
    en.show_automatic_downloads = true;
    en.automatic_downloads_checked = true;
    const UiContent en_content = BuildContent(en);
    EXPECT_EQ(en_content.buttons[2].label, std::string(item.english_button));
    EXPECT_TRUE(en_content.buttons[2].is_default);
    EXPECT_FALSE(en_content.checkbox.visible);

    ContentInput zh = en;
    zh.strings = &Chinese();
    const UiContent zh_content = BuildContent(zh);
    EXPECT_EQ(zh_content.buttons[2].label, std::string(item.chinese_button));
    EXPECT_FALSE(zh_content.checkbox.visible);
    for (const auto* content : {&en_content, &zh_content}) {
      EXPECT_TRUE(content->heading.find(en.app_name) != std::string::npos);
      EXPECT_TRUE(content->detail.find(en.app_name) == std::string::npos);
      EXPECT_TRUE(content->detail.find(en.update_display_version) != std::string::npos);
      EXPECT_TRUE(content->detail.find(en.current_version) != std::string::npos);
    }
  }

  ContentInput store_err = Input(UiState::kError);
  store_err.error_step = UiErrorStep::kOpenStore;
  store_err.error_code = "invalid-store-target";
  EXPECT_EQ(BuildContent(store_err).heading, "An error occurred while opening the store.");
  EXPECT_EQ(BuildContent(store_err).detail,
            "No valid store page is configured for this update. Try again later, or contact the developer.");
  store_err.strings = &Chinese();
  EXPECT_EQ(BuildContent(store_err).heading, "打开应用商店时出错");
  EXPECT_EQ(BuildContent(store_err).detail, "未配置有效的应用商店页面地址。请稍后再试，或联系开发者。");
}

DAZZLE_TEST(updater_ui_content_aligns_build_metadata_in_available_detail) {
  // When the displayed update version omits +build, strip +build from the current version.
  ContentInput marketing = Input(UiState::kAvailable);
  marketing.current_version = "1.0.0+25";
  marketing.update_version = "1.1.0+30";
  marketing.update_display_version = "1.1.0";
  EXPECT_EQ(BuildContent(marketing).detail, "New version 1.1.0 · Current version 1.0.0");

  marketing.strings = &Chinese();
  EXPECT_EQ(BuildContent(marketing).detail, "最新版本 1.1.0，当前版本 1.0.0。");

  // Pre-release identifiers are preserved while build metadata is stripped.
  ContentInput prerelease = Input(UiState::kAvailable);
  prerelease.current_version = "1.0.0-dev.6+27";
  prerelease.update_version = "1.0.0-dev.7";
  prerelease.update_display_version = "1.0.0-dev.7";
  EXPECT_EQ(BuildContent(prerelease).detail,
            "New version 1.0.0-dev.7 · Current version 1.0.0-dev.6");

  // When the displayed update version includes +build, keep +build on both sides.
  ContentInput build_upgrade = Input(UiState::kAvailable);
  build_upgrade.current_version = "1.0.0+25";
  build_upgrade.update_version = "1.0.0+26";
  build_upgrade.update_display_version = "1.0+26";
  EXPECT_EQ(BuildContent(build_upgrade).detail, "New version 1.0+26 · Current version 1.0.0+25");

  ContentInput newer_with_build = Input(UiState::kAvailable);
  newer_with_build.current_version = "1.0.0+25";
  newer_with_build.update_version = "1.1.0+30";
  newer_with_build.update_display_version = "1.1.0+30";
  EXPECT_EQ(BuildContent(newer_with_build).detail,
            "New version 1.1.0+30 · Current version 1.0.0+25");

  // Never strip +build if doing so would make current and update versions look equal.
  ContentInput same_base = Input(UiState::kAvailable);
  same_base.current_version = "1.0.0+25";
  same_base.update_version = "1.0.0+26";
  same_base.update_display_version = "1.0";
  EXPECT_EQ(BuildContent(same_base).detail, "New version 1.0 · Current version 1.0.0+25");

  // UpToDate keeps the raw current version (no second version to align with).
  ContentInput up_to_date = Input(UiState::kUpToDate);
  up_to_date.current_version = "1.0.0+25";
  EXPECT_EQ(BuildContent(up_to_date).detail,
            "Test App 1.0.0+25 is currently the newest version available.");
}
