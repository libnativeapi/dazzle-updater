#include "preview.h"

#include "../../src/updater_ui_content.h"

namespace dazzle_updater::demo {
using namespace internal;

namespace {

bool Chinese() {
  static const bool zh = &GetUiStrings() == &UiStringsFor({"zh-Hans"});
  return zh;
}

// Only user actions advance the preview. In particular, progress never depends
// on a timer, and neither the updater port nor the preferences store is involved.
UiContent Frame(const ContentInput& input) {
  auto content = BuildContent(input);
  if (input.state == UiState::kInstalling) {
    content.closable = true;
    content.buttons.push_back({Chinese() ? "关闭预览" : "Close Preview", UiEventKind::kCancel});
  }
  return content;
}

UiContent Advance(ContentInput& input, const UiEvent& event) {
  if (event.kind == UiEventKind::kCheckboxChanged) {
    input.automatic_downloads_checked = event.flag;
  } else if (event.kind != UiEventKind::kPrimary || input.update_action == "open-store") {
    return {};
  } else if (input.state == UiState::kPermission) {
    input.state = UiState::kChecking;
  } else if (input.state == UiState::kAvailable) {
    input.state = UiState::kDownloading;
  } else if (input.state == UiState::kReady || input.state == UiState::kDownloaded) {
    input.state = UiState::kInstalling;
  } else {
    return {};
  }
  return Frame(input);
}

}  // namespace

const char* PreviewTitle() {
  return Chinese() ? "界面预览" : "UI Preview";
}

const char* PreviewHint() {
  return Chinese() ? "界面预览使用模拟数据，不会下载、安装或打开商店。"
                   : "UI Preview never downloads, installs or opens a store.";
}

const std::vector<PreviewItem>& PreviewItems() {
  const bool zh = Chinese();
  const char* stores = zh ? "商店更新" : "Store Updates";
  const char* errors = zh ? "错误提示" : "Errors";
  static const std::vector<PreviewItem> items = {
      {"", zh ? "询问自动检查" : "Automatic Check Permission", UiState::kPermission},
      {"", zh ? "正在检查" : "Checking", UiState::kChecking},
      {"", zh ? "发现新版本" : "Update Available", UiState::kAvailable},
      {"", zh ? "发现新版本（无说明）" : "Update Without Notes", UiState::kAvailable, "no-notes"},
      {"", zh ? "正在下载" : "Downloading", UiState::kDownloading},
      {"", zh ? "正在下载（大小未知）" : "Downloading (Unknown Size)", UiState::kDownloading,
       "unknown-size"},
      {"", zh ? "已在后台下载" : "Downloaded in Background", UiState::kDownloaded},
      {"", zh ? "准备安装" : "Ready to Install", UiState::kReady},
      {"", zh ? "正在安装" : "Installing", UiState::kInstalling},
      {"", zh ? "已是最新版本" : "Up to Date", UiState::kUpToDate},
      {stores, zh ? "询问自动检查" : "Automatic Check Permission", UiState::kPermission, "store"},
      {stores, "App Store", UiState::kAvailable, "appstore"},
      {stores, "TestFlight", UiState::kAvailable, "testflight"},
      {stores, "Microsoft Store", UiState::kAvailable, "msstore"},
      {errors, zh ? "检查失败" : "Check Failed", UiState::kError, "network"},
      {errors, zh ? "索引无效" : "Invalid Index", UiState::kError, "invalid-index"},
      {errors, zh ? "不支持的格式" : "Unsupported Format", UiState::kError, "unsupported-format"},
      {errors, zh ? "配置无效" : "Invalid Configuration", UiState::kError, "invalid-channel"},
      {errors, zh ? "无法确认安装来源" : "Unknown Distribution", UiState::kError,
       "unknown-distribution"},
      {errors, zh ? "商店目标无效" : "Invalid Store Target", UiState::kError,
       "invalid-store-target"},
      {errors, zh ? "打开商店失败" : "Store Launch Failed", UiState::kError, "store-open",
       UiErrorStep::kOpenStore},
      {errors, zh ? "下载失败" : "Download Failed", UiState::kError, "network",
       UiErrorStep::kDownload},
      {errors, zh ? "验签失败" : "Invalid Signature", UiState::kError, "signature",
       UiErrorStep::kDownload},
      {errors, zh ? "空间不足" : "Insufficient Space", UiState::kError, "disk-space",
       UiErrorStep::kDownload},
      {errors, zh ? "安装包丢失" : "Missing Package", UiState::kError, "package-missing",
       UiErrorStep::kInstall},
      {errors, zh ? "目标不匹配" : "Target Mismatch", UiState::kError, "target-mismatch",
       UiErrorStep::kInstall},
      {errors, zh ? "权限不足" : "Permission Denied", UiState::kError, "permission",
       UiErrorStep::kInstall},
      {errors, zh ? "安装位置无效" : "App Location", UiState::kError, "app-location",
       UiErrorStep::kInstall},
      {errors, zh ? "安装失败" : "Installation Failed", UiState::kError, "installer",
       UiErrorStep::kInstall},
      {errors, zh ? "未知错误" : "Unknown Error", UiState::kError, "unknown"},
  };
  return items;
}

bool ShowPreview(int index, UiRunner& runner) {
  const auto& items = PreviewItems();
  if (index < 0 || index >= static_cast<int>(items.size())) {
    return false;
  }
  const auto& item = items[index];
  const std::string variant = item.variant;
  ContentInput input;
  input.state = item.state;
  input.app_name = runner.GetAppName();
  input.accent_color = runner.GetAccentColor();
  const std::string appearance = runner.GetAppearance();
  input.appearance = appearance == "system" ? std::string() : appearance;
  input.background_color = runner.GetBackgroundColor();
  input.current_version = "1.0.0";
  input.update_version = "2.0.0";
  input.show_automatic_downloads = variant != "store";
  input.progress = 0.42;
  input.downloaded_bytes = 21000000;
  input.update_size = variant == "unknown-size" ? 0 : 50000000;
  if (item.state == UiState::kError) {
    input.error_step = item.error_step;
    input.error_code = variant;
    input.error_message = "Demo: " + variant;
  } else if (item.state == UiState::kAvailable || item.state == UiState::kDownloaded) {
    if (variant == "appstore" || variant == "testflight" || variant == "msstore") {
      input.update_action = "open-store";
      input.update_distribution = variant;
      if (variant == "testflight") {
        input.current_version = "1.0.0+25";
        input.update_version = "1.0.0+26";
      }
    }
    if (variant != "no-notes") {
      input.release_notes =
          Chinese() ? "### 更新内容\n\n- 改进了更新提示和下载进度显示。\n- 修复了窗口布局问题。"
                    : "### What's new\n\n- Improved update prompts and download progress.\n- Fixed "
                      "window layout issues.";
    }
  }
  return runner.ShowPreview(
      Frame(input), [input](const UiEvent& event) mutable { return Advance(input, event); });
}

}  // namespace dazzle_updater::demo
