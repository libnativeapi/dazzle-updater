# UpdaterUI：内置更新界面

[Updater](updater.md) 不带 UI，界面由应用自己画。`UpdaterUI` 是给不想自己画界面的应用准备的
可选模块：用原生界面带用户走完"检查 → 查看更新说明 → 下载 → 安装并重启"的全过程。
它只是 Updater 的一个使用者，所有数据和动作都来自 Updater，不增加新的更新逻辑。

两种用法可以并存，但同一时刻只走一条流程：`UpdaterUI` 进行中时，应用直接调用 Updater 的
动作会得到 `"another operation is in progress"`，反之亦然。

## 目标与边界

- 原生外观：macOS 用 AppKit 的系统控件，三个窗口 1:1 复刻 Sparkle 2.x；Windows 用 Windows App SDK 的 WinUI 3 控件；
  Linux 用 GTK 4 自己的控件（见"外观"）。不用 WebView。
- 一行代码接入：配好 Updater 的数据源和公钥，菜单项里调用 `CheckForUpdates()` 即可。
- 窗口实现和调度由 core 负责。macOS 可用于 Flutter、Qt、Electron 和原生应用；
  Windows 目前要求 WinUI 3 宿主，Linux 要求 GTK 4 宿主。

目前界面由两个更新窗口和一个只出现一次的询问窗口组成（见"窗口与流程"）。模块名不叫 window，是为以后留出其它形式的界面，
例如后台检查发现更新时改用系统通知（macOS 通知中心、Windows toast），而不必改名。

**暂不包含**（后续再设计）：系统通知、宿主定时器本身（核心已提供到期判断与调度入口，定时唤醒由宿主负责）、"退出时安装"、匿名系统信息上报、
自定义文案、自定义窗口内容、移动端界面。

**不做**：独立的"正在解压"阶段。Sparkle 在下载后先解压再进入 Ready；dazzle updater 的签名校验在
`DownloadUpdate()` 里完成，macOS 的解压发生在 `InstallUpdate()` 里（见 [updater.md](updater.md)），
解压的时间已经包含在 Installing 里，没有可以单独显示的步骤。

## 公共接口

新模块，`src/updater_ui.h`：

```cpp
class UpdaterUI {
 public:
  static UpdaterUI& GetInstance();

  // 用户发起的检查（"检查更新…"菜单项）：立即显示窗口并进入"正在检查"，走完整流程；
  // 已是最新、出错都会在窗口里告诉用户。已有更新窗口在显示时，只把它带到前台。
  // 返回 false 表示本平台没有内置界面。
  bool CheckForUpdates();

  // 静默检查（应用启动时、应用自己的定时器）：只在发现更新时显示窗口；
  // 已是最新、出错、或发现的是用户跳过或仍在稍后提醒期内的版本时什么都不显示。
  // 已有更新窗口在显示时什么都不做。
  // 用户关闭了自动检查时直接返回；用户还没回答过时先显示询问窗口（见"首次询问"）。
  // 返回 false 表示本平台没有内置界面。
  bool CheckForUpdatesInBackground();

  // 按调度规则执行静默检查（常驻应用启动、宿主定时器、系统唤醒恢复时调用）：
  // 仅在到期时才发起后台检查；未回答首次询问时弹出询问窗口；用户拒绝自动检查、
  // 窗口显示中、已有任务在运行或未到期（检查间隔、失败退避、稍后提醒）时直接返回。
  // 返回 false 表示本平台没有内置界面。
  bool CheckForUpdatesIfDue();

  // 当前是否已到期需要执行定时检查（等价于 GetNextUpdateCheckDelaySeconds() == 0）。
  bool IsUpdateCheckDue() const;

  // 距离下一次定时自动检查还剩多少秒：
  // -1 表示本平台无界面或用户关闭了自动检查；0 表示立即可检查（或首次询问）；>0 表示剩余秒数。
  int64_t GetNextUpdateCheckDelaySeconds() const;

  // 上一次成功检查更新的 Unix 时间戳（秒）；从未成功检查过时返回 0。
  int64_t GetLastUpdateCheckTime() const;

  // 定时检查间隔（秒），持久化保存。默认 86400（24 小时）；传入 0 恢复默认；
  // 负数忽略；正数夹紧到 [3600, 31536000]（1 小时至 365 天）。
  void SetUpdateCheckInterval(int64_t seconds);
  int64_t GetUpdateCheckInterval() const;

  // 稍后提醒（snooze），持久化保存。传入正数从当前起顺延提醒（上限 30 天），
  // 传入 0 立即清除，负数忽略。在 Available / Downloaded / Ready 点"以后再说"或关闭窗口也会设置它。
  void SnoozeUpdateReminder(int64_t seconds);
  int64_t GetSnoozeUntil() const;

  // 是否有更新窗口正在显示。应用可据此禁用"检查更新…"菜单项。
  bool IsVisible() const;

  // 窗口文案里使用的应用名。默认取自平台：macOS 为主 bundle 的 CFBundleName，
  // Windows 为主程序 VERSIONINFO 的 ProductName。SetAppName("") 恢复默认。
  void SetAppName(const std::string& name);
  std::string GetAppName() const;

  // 更新窗口的主题色。传入 #RRGGBB，空字符串恢复平台默认值。
  void SetAccentColor(const std::string& color);
  std::string GetAccentColor() const;

  // 更新窗口的浅深色外观。支持 "light"、"dark"、"system"，空字符串恢复 "system"。
  void SetAppearance(const std::string& appearance);
  std::string GetAppearance() const;

  // 更新窗口的背景色。传入 #RRGGBB，空字符串恢复平台默认值。
  void SetBackgroundColor(const std::string& color);
  std::string GetBackgroundColor() const;

  // 用户是否同意自动检查更新：为 false 时 CheckForUpdatesInBackground() 什么都不做。
  // 用户在询问窗口里的回答、应用在自己的设置界面里的修改都落到这里；调用过 Set 就不再询问。
  void SetAutomaticChecksEnabled(bool enabled);
  bool IsAutomaticChecksEnabled() const;

  // 静默检查发现更新时是否先在后台下载，下载完成再显示窗口（见"自动下载"）。默认 false。
  void SetAutomaticDownloadsEnabled(bool enabled);
  bool IsAutomaticDownloadsEnabled() const;

  // 应用是否允许自动下载。为 false 时窗口里不出现自动下载的复选框，
  // IsAutomaticDownloadsEnabled() 恒为 false。默认 true。
  void SetAutomaticDownloadsAllowed(bool allowed);
  bool IsAutomaticDownloadsAllowed() const;

  // 忘掉用户的回答与全部持久化调度状态——自动检查的回答、自动下载的选择、跳过的版本、
  // 检查间隔、上次成功检查时间、失败退避与稍后提醒——回到首次运行的状态：
  // 下一次 CheckForUpdatesInBackground() / CheckForUpdatesIfDue() 会重新询问，
  // 跳过或稍后提醒的版本会再次被提示。
  // 供应用自己的"重置"路径以及演示、测试重复走流程时使用；三个桌面平台都写回各自的存储。
  void ResetPreferences();
};
```

- 生成的 C ABI 为 `dazzle_updater_ui_check_for_updates()` 等；binding 中为
  `UpdaterUI.instance.checkForUpdates()`（Dart）、`UpdaterUI::instance().check_for_updates()`
  （Rust）、`UpdaterUI.Instance.CheckForUpdates()`（C#）。
- 数据源、当前版本、公钥全部沿用 Updater 的配置，`UpdaterUI` 不重复提供。
- 整个模块可以用 `-DDAZZLE_WITH_UPDATER_UI=OFF` 裁掉（默认 `ON`）：两个入口和 C ABI 照常存在、
  照常返回 false，但两个窗口的实现、平台偏好存储、Markdown 渲染和 md4c 都不参与编译，AppKit /
  Direct2D 这些系统 UI 框架也不链接。源码里没有一处 `#ifdef`：这个选项只决定 CMake 编哪个文件
  （见"实现分层"），所以两种构建的 ABI 相同，应用和 binding 换一种构建方式照样链接和运行。

## 主题色

应用可随时调用 `UpdaterUI::GetInstance().SetAccentColor("#7C3AED")`，为内置窗口指定强调色。
颜色为 sRGB，必须包含 `#` 和六位十六进制数字，大小写均可。无效输入保留原值，传入空字符串恢复平台配色。
`GetAccentColor()` 返回设置的原值，跟随平台时返回空字符串（C ABI 返回 `NULL`）。

主题色只在当前进程中生效，不写入用户偏好，`ResetPreferences()` 也不会清除它。已有窗口时，
状态机将新颜色交给后端，在 UI 线程上原地更新控件。切换主题色或恢复默认值都不重新检查更新、不激活
窗口，保留下载进度、焦点、更新说明的滚动位置和文本选区。后续窗口使用最新的设置。

- macOS 通过 AppKit 的 `bezelColor` 设置默认按钮和复选框，并设置更新说明链接的颜色。
  设置主题色后，进度条由 `NSProgressIndicator` 子类绘制，保留系统控件的无障碍语义。下载进度和
  下载完成时的填充使用主题色，检查、安装和未知大小的下载使用同色的往返动画。启用“减少动态效果”
  时，色块停在轨道中间。清空主题色后恢复系统进度条。
- Windows 只覆盖更新窗口内的 WinUI 3 资源，作用于默认按钮、选中的复选框、进度条和链接。
  高对比度模式下沿用系统配色。
- Linux 只为更新窗口设置 GTK 样式，作用于默认按钮、选中的复选框、进度条和链接。
  在 Omarchy 下保留主题的按钮样式与布局，覆盖其强调色和已开启的开关滑块颜色。

## 浅深色外观

应用可随时调用 `UpdaterUI::GetInstance().SetAppearance("dark")`（支持 `"light"`、`"dark"`、`"system"`，
传入空字符串恢复 `"system"`），为内置更新窗口指定浅深色外观。无效输入保留原值，
`GetAppearance()` 默认返回 `"system"`。

该设置只在当前进程生效，不写入用户偏好，`ResetPreferences()` 不会清除它，也不修改宿主应用或系统的全局主题。
已有窗口时，后端在 UI 线程原地切换外观，不重新检查更新、不激活窗口，保留进度、焦点、滚动位置和文本选区。

- macOS 为更新窗口设置 `NSWindow.appearance`（并在开启“增强对比度”时保留对应高对比度 `NSAppearance`），
  `"system"` 时置空以继承 `NSApp.appearance` / 系统外观。
- Windows 在更新窗口根元素设置 `RequestedTheme`（`Light` / `Dark` / `Default`），同步更新背景、卡片、
  次级文本、标题栏按钮与 DWM 窗口框架色；高对比度模式下沿用系统配色。
- Linux 在非 Omarchy 且目标外观与当前 GTK 主题不一致时，仅向 `window.dazzle_updater` 注入浅/深色样式表；
  Omarchy 下当目标浅深色与当前调色板明暗相反时，派生对应明暗的调色板。

## 背景色

应用可随时调用 `UpdaterUI::GetInstance().SetBackgroundColor("#1E1E2E")`，为内置更新窗口指定背景色。
颜色为 sRGB，必须包含 `#` 和六位十六进制数字，大小写均可。无效输入保留原值，传入空字符串恢复平台默认背景色。
`GetBackgroundColor()` 返回设置的原值，跟随平台时返回空字符串（C ABI 返回 `NULL`）。

该设置只在当前进程生效，不写入用户偏好，`ResetPreferences()` 不会清除它，也不修改宿主应用或系统的全局主题。
已有窗口时，后端在 UI 线程原地更新背景色，不重新检查更新、不激活窗口，保留下载进度、焦点、滚动位置和文本选区。
当外观为 `"system"` 时，控件和文字的浅深色会自动适配背景色明暗以保持可读性；通过 `SetAppearance()` 显式指定
`"light"` 或 `"dark"` 时，控件与文字明暗以该设置为准。

- macOS 设置 `NSWindow.backgroundColor`（结合透明标题栏覆盖整个窗口表面），并基于背景色派生更新说明卡片填充色；
  外观为 `"system"` 时按背景色明暗自动切换对应的 `NSAppearance`（并保留“增强对比度”外观）。
- Windows 设置更新窗口根容器背景及派生的更新说明卡片背景与边框，并同步标题栏按钮、次级文本与 DWM 窗口框架色；
  高对比度模式下沿用系统配色。
- Linux 仅向 `window.dazzle_updater` 注入基于自定义背景色派生的窗口、标题栏、按钮与更新说明区域样式；
  Omarchy 下覆盖调色板背景并同步派生下沉背景、次级前景色与选区色。

## 用户偏好

Updater 不持久化任何状态；`UpdaterUI` 按应用与用户隔离保存用户选择与定时调度状态：

| 偏好 | 含义 | macOS（✅ 已实现：`NSUserDefaults` 标准域） | Windows（✅ 已实现：`HKCU\Software\{公司名}\{应用名}\dazzle_updater`） | Linux（✅ 已实现：`$XDG_CONFIG_HOME/dazzle/<应用名>.conf`） |
|---|---|---|---|---|
| 自动检查 | 未回答 / 是 / 否 | `DazzleUpdaterAutomaticChecks` | `AutomaticChecks`（DWORD `1`/`0`，缺省为未回答） | `AutomaticChecks`（`1`/`0`，缺省为未回答） |
| 自动下载 | 是 / 否 | `DazzleUpdaterAutomaticDownloads` | `AutomaticDownloads`（DWORD `1`/`0`） | `AutomaticDownloads`（`1`/`0`） |
| 跳过的版本 | 版本号或无 | `DazzleUpdaterSkippedVersion` | `SkippedVersion`（`REG_SZ`） | `SkippedVersion` |
| 检查间隔 | 秒（缺省 86400） | `DazzleUpdaterCheckInterval` | `CheckInterval`（`REG_QWORD`） | `CheckInterval` |
| 上次成功检查 | Unix 时间戳（秒） | `DazzleUpdaterLastCheckTime` | `LastCheckTime`（`REG_QWORD`） | `LastCheckTime` |
| 连续失败次数 | 后台检查连续失败次数 | `DazzleUpdaterConsecutiveCheckFailures` | `ConsecutiveCheckFailures`（`REG_DWORD`） | `ConsecutiveCheckFailures` |
| 下次重试时间 | 失败退避截止 Unix 时间戳（秒） | `DazzleUpdaterNextRetryTime` | `NextRetryTime`（`REG_QWORD`） | `NextRetryTime` |
| 稍后提醒截止 | 稍后提醒截止 Unix 时间戳（秒） | `DazzleUpdaterSnoozeUntil` | `SnoozeUntil`（`REG_QWORD`） | `SnoozeUntil` |
| 稍后提醒版本 | 被稍后提醒的版本号 | `DazzleUpdaterSnoozedVersion` | `SnoozedVersion`（`REG_SZ`） | `SnoozedVersion` |

macOS 首次读写时会迁移旧前缀的偏好键；新键已存在时以新值为准，并删除旧键，避免清除设置后旧值再次生效。

读写走内部的一条缝（`src/foundation/updater_ui_preferences.h`）：`platform/<os>/updater_ui_preferences_<os>.*`
提供平台持久化存储，没有该文件的平台编译跨平台默认实现（`foundation/updater_ui_preferences_default.cpp`），
把回答留在内存中——同一次运行内行为一致，但进程退出后不保留（`UiPreferredLanguages()` 也返回空列表，文案回退为英文）。

- **macOS**：已实现 `updater_ui_preferences_macos.mm`（`NSUserDefaults` 标准域）；当以 `-DDAZZLE_WITH_UPDATER_UI=OFF` 构建时，该文件随 `updater_ui_*` 一并被剔除，偏好退回内存默认实现。
- **Windows**：已实现 `updater_ui_preferences_windows.cpp`（`HKCU\Software\{公司名}\{应用名}\dazzle_updater`，无 `CompanyName` 时退化为 `HKCU\Software\{应用名}\dazzle_updater`，公司名/应用名取自 `VERSIONINFO` 并在缺失时回退到可执行文件名；系统首选语言通过 Win32 MUI 首选 UI 语言接口读取），不依赖 WinUI 3。因此 `DAZZLE_WITH_UPDATER_UI=ON` 且缺少 Windows App SDK 时偏好仍持久化落盘；仅当显式以 `-DDAZZLE_WITH_UPDATER_UI=OFF` 裁掉整个 UI 模块时，才退回内存默认实现。`ResetPreferences()` 只删除当前应用子键下 `dazzle_updater` 管理的这些值，不影响其它应用或同键中的其它键值。
- **Linux**：已实现 `updater_ui_preferences_linux.cpp`（`$XDG_CONFIG_HOME/dazzle/<应用名>.conf`，缺省 `~/.config/dazzle/<应用名>.conf`，文件名取可执行文件名），不依赖 GSettings、dconf 或 GTK 4。因此 `DAZZLE_WITH_UPDATER_UI=ON` 且缺少 GTK 4 时，偏好仍持久化落盘；仅当显式以 `-DDAZZLE_WITH_UPDATER_UI=OFF` 裁掉整个 UI 模块时，才退回内存默认实现。
- **iOS / Android / OHOS**：无平台文件，均使用跨平台内存默认实现。

## 定时检查、失败退避与稍后提醒

core 提供统一的到期判断与调度入口，不内置常驻系统定时器；宿主可在应用启动、定时器触发或系统睡眠恢复时调用 `CheckForUpdatesIfDue()`，并依据 `GetNextUpdateCheckDelaySeconds()` 安排下一次唤醒：

- **检查间隔**：默认 24 小时（`86400` 秒），通过 `SetUpdateCheckInterval(seconds)` 配置并持久化；`0` 恢复默认，负数忽略，正数夹紧到 `[3600, 31536000]` 秒（1 小时至 365 天）。无论手动还是后台检查，只要检查成功即刷新 `LastCheckTime` 并清零失败退避。
- **失败退避与抖动**：后台检查失败时递增连续失败次数，按有界指数退避计算下次允许重试时间——基础间隔从 5 分钟（`300` 秒）起每次翻倍，上限 24 小时（`86400` 秒），并叠加 `±20%` 的有界确定性抖动（由应用名、失败次数与时间戳派生），避免多端同时重试。手动或后台检查一旦成功即清零退避状态。
- **稍后提醒（Snooze）**：用户在 Available、Downloaded 或 Ready 窗口点击“以后再说”/关闭窗口时，记录当前版本号与稍后提醒截止时间（默认顺延一个检查间隔），宿主也可通过 `SnoozeUpdateReminder(seconds)` 显式设置（上限 30 天，`0` 立即清除）。在稍后提醒期内，`CheckForUpdatesIfDue()` 不发起定时检查，同一版本的后台检查也不再弹窗；到期后自动重新提示。发现**更新的版本**、用户点击“跳过此版本”、用户发起手动 `CheckForUpdates()`、检查结果为已是最新，或调用 `ResetPreferences()` 时均会清除稍后提醒。
- **跳过版本 vs 稍后提醒**：跳过版本会跨检查周期持久忽略该版本号，直到出现更新的版本（或手动检查）；稍后提醒只在截止时间前暂缓提示，到期后仍可提醒同一版本。更新的版本同时覆盖两者。
- **拒绝自动检查**：用户拒绝自动检查后，`IsUpdateCheckDue()` 恒为 `false`，`GetNextUpdateCheckDelaySeconds()` 返回 `-1`，`CheckForUpdatesIfDue()` 与 `CheckForUpdatesInBackground()` 均不发送任何网络请求；手动 `CheckForUpdates()` 仍可正常检查，并在后台检查进行中时接管其结果。
- **睡眠恢复、连续唤醒与时钟回拨**：
  - 睡眠恢复后墙钟大幅前进时，仅触发一次检查，不会按错过的周期连发多次补检；检查或下载进行中及窗口可见时，连续唤醒不会产生重复请求。
  - 运行期内同时结合单调时钟与墙钟追踪剩余等待时间：系统墙钟向前跳变时按较大经过时间推进（兼容休眠期间单调时钟暂停），系统墙钟向后回拨时按单调时钟保持剩余时间并重新锚定持久化时间戳；跨进程重启遇到未来时间戳时按回拨差值/退避上限归一化，既不会把下次检查推迟到遥远未来，也不会因回拨立即重复请求。

典型用法：

```cpp
dazzle_updater::ReleaseIndexSource::GetInstance().SetUrl("https://example.com/myapp/releases.json");
dazzle_updater::Updater::GetInstance().SetPublicKey("pfIShU4dEXqPd5ObYNfDBiQWcXozk7estwzTnF9BamQ=");

// 应用启动后：
dazzle_updater::UpdaterUI::GetInstance().CheckForUpdatesInBackground();

// "检查更新…"菜单项：
dazzle_updater::UpdaterUI::GetInstance().CheckForUpdates();
```

## 线程

- 所有方法**立即返回**，不阻塞调用方。macOS 可从任意线程调用；Windows 首次检查要从
  宿主的 XAML UI 线程调用，建立调度后可从任意线程调用；Linux 需要初始化 GTK 并运行主循环。
- 模块内部自己调度：Updater 的阻塞动作在模块自己的工作线程上执行；界面操作切到平台的 UI 线程——
  macOS 投递到主线程（`dispatch_async(dispatch_get_main_queue(), ...)`）；Windows 首次检查在
  宿主的 XAML UI 线程上调用，后端随后通过自己的消息窗口投递工作。Linux 用
  `g_main_context_invoke_full()` 把窗口操作投递给**应用自己的 GTK 主线程**：GTK 不是线程安全的，
  也只能由初始化它的线程使用，所以 Linux 要求应用是 GTK 应用（`gtk_init()` 已经有主循环），
  否则 `CheckForUpdates()` 与 `CheckForUpdatesInBackground()` 返回 false，什么都不显示。
- 这是 dazzle updater 里唯一自带线程的模块；Updater 本身仍然没有线程（见 [updater.md](updater.md)）。

## 窗口与流程

更新流程由两个窗口承载，按常见更新框架的分法划分（Sparkle 的 `SUUpdateAlert` / `SUStatusController`、
NetSparkle 的 `UpdateAvailableWindow` / `DownloadProgressWindow`、AutoUpdater.NET 的
`UpdateForm` / `DownloadUpdateDialog`）：

| 窗口 | 负责的状态 | 布局 |
|---|---|---|
| **UpdateAvailableWindow** | Available、Downloaded | 应用图标与版本信息、可滚动的更新说明、自动下载复选框、按钮；可调整大小 |
| **UpdateStatusWindow** | Checking、Downloading、Ready、Installing、UpToDate、Error | 应用图标、一行状态或进度条、按钮；固定大小的紧凑布局 |

另有 **UpdatePermissionWindow**，只在首次静默检查前出现一次（见"首次询问"），不参与下面的状态机。

- 同一时刻最多显示一个窗口。流程在两个窗口之间转换时（Checking → Available、Available → Downloading），
  先显示新窗口再关闭旧窗口，新窗口以旧窗口的中心为中心，看起来是原地替换。
- 同一窗口内的状态转换（例如 Downloading → Ready）只更新窗口内容，不重建窗口。
- 两个窗口都非模态、不依附于应用的任何窗口，显示时带到前台。不另外弹出对话框：已是最新、
  出错也显示在 UpdateStatusWindow 里。

```mermaid
stateDiagram-v2
    [*] --> Checking: CheckForUpdates()
    [*] --> Downloaded: CheckForUpdates()，已有下载好的更新
    [*] --> Silent: CheckForUpdatesInBackground()
    Silent --> Available: 发现更新
    Silent --> SilentDownloading: 发现更新，且开启了自动下载
    SilentDownloading --> Downloaded: 下载并校验完成
    SilentDownloading --> [*]: 出错（不显示）
    Silent --> [*]: 已是最新 / 出错 / 跳过的版本（不显示）
    Checking --> Available: 发现更新
    Checking --> UpToDate: 已是最新
    Checking --> Error: 出错
    Available --> Downloading: 安装更新
    Available --> [*]: 以后再说 / 跳过此版本
    Downloaded --> Installing: 安装并重新启动
    Downloaded --> [*]: 以后再说 / 跳过此版本
    Downloading --> Ready: 下载并校验完成
    Downloading --> Error: 出错
    Downloading --> [*]: 取消
    Ready --> Installing: 安装并重新启动
    Ready --> [*]: 以后再说
    Installing --> [*]: 应用退出
    Installing --> Error: 安装器启动失败
    UpToDate --> [*]
    Error --> [*]
```

| 状态 | 窗口 | 窗口内容 | 按钮 | 调用的 Updater 方法 |
|---|---|---|---|---|
| Checking | Status | 不确定进度条，"正在检查更新…" | 取消 | `CheckForUpdates()` |
| Available | Available | 应用图标；"{应用名} 有新版本可用"；"最新版本 {新版本}，当前版本 {当前版本}。"；可滚动的更新说明；复选框"以后自动下载并安装更新" | 跳过此版本 ··· 以后再说 · **安装更新** | `GetUpdateDisplayVersion()`、`GetUpdateReleaseNotes()` 等 |
| Downloaded | Available | 同 Available，标题为"{应用名} 更新已下载"，说明为"现在安装版本 {新版本} 并重新启动应用吗？" | 跳过此版本 ··· 以后再说 · **安装并重新启动** | `IsUpdateDownloaded()` |
| Downloading | Status | 确定进度条，"已下载 12.3 MB / 46.0 MB"；总大小未知时为不确定进度条 | 取消 | `DownloadUpdate()`；每 100 ms 读 `GetDownloadProgress()`；取消时 `CancelDownload()` |
| Ready | Status | "更新已准备就绪" | 以后再说 · **安装并重新启动** | — |
| Installing | Status | "正在安装…"（很短） | 无 | `InstallUpdate()`，成功后退出应用（见下） |
| UpToDate | Status | "{应用名} {当前版本} 已是最新版本。" | **好** | — |
| Error | Status | 标题按步骤："检查更新时出错" / "下载更新时出错" / "安装更新时出错"；说明按 `GetErrorCode()` 取文案（见"错误文案"），附 `GetErrorMessage()` 作为详细信息 | **好** | — |

- Checking 状态的"取消"只关闭窗口：Updater 的检查不可中断，工作线程上的检查会跑完，结果被丢弃；
  在它结束前再次调用 `CheckForUpdates()` 会重新显示窗口并沿用这次检查。
- 粗体为默认按钮（回车触发）；Esc 与关闭窗口等同于"以后再说"或"取消"。
- 下载中关闭窗口视为取消。Ready、Downloaded 状态下选"以后再说"，已下载的文件在本次进程内保留：
  之后调用 `CheckForUpdates()` 直接显示 Downloaded，不重新检查（重新检查会让 Updater 清空结果）；
  `CheckForUpdatesInBackground()` 什么都不做。进程退出后不保留，这是 Updater"状态不持久化"的直接结果。
- 复选框"以后自动下载并安装更新"对应 `SetAutomaticDownloadsEnabled()`，勾选即写入用户偏好，
  不需要等用户点按钮；`IsAutomaticDownloadsAllowed()` 为 false 或当前为商店分发更新（`GetUpdateAction() == "open-store"`）时不显示。
- `apple-auto` 在检查工作线程上验证安装来源。识别失败时，手动检查显示检查错误，已授权的后台检查静默结束。下次检查重试。首次自动检查授权仍在验证之前进行。
- 商店分发更新（`appstore`、`msstore`、`testflight`）：
  - 主按钮文案按分发平台显示：**前往 App Store 更新**（`Update in App Store`）、**前往 Microsoft Store 更新**（`Update in Microsoft Store`）或 **在 TestFlight 中查看**（`View in TestFlight`）。
  - 手动检查与后台检查均只显示 Available 窗口，不自动下载，也不自动打开商店；必须等待用户点击主按钮才调用 `Updater::OpenUpdateStore()`。
  - 打开商店成功后关闭窗口，不退出应用，也不标记安装成功；打开失败（如目标缺失、非法或系统无法打开）时切到 Error 状态，标题为"打开应用商店时出错"（`An error occurred while opening the store.`）。
- Available 状态的当前版本展示与新版本对齐：当新版本展示（`GetUpdateDisplayVersion()`）不含 `+<build>` 且去掉当前版本的构建元数据后与新版本不同时，当前版本隐藏 `+<build>` 后缀；需要按构建号区分（如 TestFlight 同版本构建更新）或新版本展示本身带有 `+<build>` 时，两侧均保留构建号。UpToDate 仍原样显示当前版本。
- 更新说明为空但有 `GetUpdateReleaseNotesUrl()` 时，UpdateAvailableWindow 显示"查看更新说明"链接，
  用系统浏览器打开，此时没有更新说明区域，窗口为固定大小。
- Installing 状态没有按钮，窗口也不能关闭。

### 跳过此版本

- "跳过此版本"把这次更新的版本号（`GetUpdateVersion()`）写入用户偏好，然后关闭窗口；
  Downloaded 状态下还会丢弃已下载的文件。
- Updater 没有"丢弃下载"的接口，所以文件留在它的缓存里，由下一次 `CheckForUpdates()` 清除
  （那正是 Updater 清空上一次结果的时机）；在那之前 UpdaterUI 不再展示它，`CheckForUpdates()`
  重新检查而不是显示 Downloaded。
- `CheckForUpdatesInBackground()` 发现的版本等于跳过的版本时，什么都不显示；比它新的版本照常提示，
  并清除跳过记录。
- `CheckForUpdates()` 是用户主动的，不受跳过影响：跳过的版本照常显示为 Available。

### 自动下载

`IsAutomaticDownloadsEnabled()` 为 true 时，`CheckForUpdatesInBackground()` 发现更新（且不是跳过的
版本）后不显示窗口，在工作线程上直接 `DownloadUpdate()`；下载并校验完成才显示 UpdateAvailableWindow
的 Downloaded 状态，用户看到的第一个窗口就是"安装并重新启动"。下载出错时什么都不显示。

期间用户主动调用 `CheckForUpdates()`：窗口显示这次下载的进度，下载继续（不重新检查）；完成后的结果
照常显示。期间再来的静默检查什么都不做。

### 首次询问

用户还没回答过"是否自动检查"时，`CheckForUpdatesInBackground()` 不检查，先显示 UpdatePermissionWindow：

| 内容 | 按钮 |
|---|---|
| 应用图标；"要自动检查更新吗？"；"{应用名} 可以自动检查新版本。你随时可以在 {应用名} 菜单中手动检查更新。"；复选框"自动下载并安装更新"（`IsAutomaticDownloadsAllowed()` 为 false 时不显示） | 不检查 · **自动检查** |

- "自动检查"：写入 `SetAutomaticChecksEnabled(true)` 和复选框的值，然后继续这次静默检查。
- “不检查”、关闭窗口或按 Esc：写入 `SetAutomaticChecksEnabled(false)`，这次和以后的静默检查都什么都不做。
- `CheckForUpdates()` 不询问，也不改动这个回答：用户主动检查走完整流程，是否自动检查仍留到第一次
  静默检查时再问。
- 应用在询问前调用过 `SetAutomaticChecksEnabled()` 的，不再询问。

## 错误文案

Error 状态的说明按 Updater 的 `GetErrorCode()`（见 [updater.md](updater.md)）取本地化文案，
`GetErrorMessage()` 的英文原文附在其后，供用户反馈问题时复制：

| 错误码 | 文案 |
|---|---|
| `network` | 无法连接到更新服务器。请检查网络连接后再试。 |
| `invalid-index` | 更新信息的格式不正确。请稍后再试，或联系开发者。 |
| `unsupported-format` | 可用更新的安装包格式不受当前系统支持。请稍后再试，或联系开发者。 |
| `signature` | 更新包的签名无效，已停止安装。请稍后再试，或联系开发者。 |
| `package-missing` | 已下载的更新包已丢失，请重新检查并下载更新。 |
| `target-mismatch` | 更新目标与已下载的安装包不匹配，已停止安装。请重新检查更新后再试。 |
| `disk-space` | 磁盘可用空间不足，无法下载更新。请清理空间后再试。 |
| `permission` | 没有权限替换 {应用名}。请在"系统设置 → 隐私与安全性 → App 管理"中允许 {应用名} 修改应用（macOS），或以有权限的账户运行。 |
| `app-location` | {应用名} 正在从只读或临时位置运行，无法原地更新。请将它移到"应用程序"文件夹，从那里重新打开后再试。 |
| `installer` | 无法启动安装程序。请稍后再试。 |
| `invalid-store-target` | 未配置有效的应用商店页面地址。请稍后再试，或联系开发者。 |
| `store-open` | 无法打开应用商店页面。请检查系统设置或网络连接后再试。 |
| `unknown-distribution` | 无法确认此应用是否来自 App Store 或 TestFlight。请稍后再试。 |
| `invalid-channel` / `invalid-distribution` | 更新渠道或分发平台配置无效。请联系开发者。 |
| 其它 | 发生了未知错误。请稍后再试。 |

表中 `permission` 与 `app-location` 的系统设置和“应用程序”文件夹提示仅适用于 macOS。
Windows 和 Linux 分别提示使用有权写入安装目录的账户重试，或从可写的非临时安装目录运行应用。

## 退出应用

`InstallUpdate()` 返回 true 后必须尽快退出进程。Updater 把这件事留给应用；`UpdaterUI` 为了
"一行接入"，自己发起平台标准的**正常退出**，让应用有机会保存状态：

| 平台 | 做法 |
|---|---|
| macOS | 主线程调用 `[NSApp terminate:nil]`，走应用的 `applicationShouldTerminate:` 流程 |
| Windows | 向本进程所有可见顶层窗口（本模块的除外）发送 `WM_CLOSE` |
| Linux | 有 `GApplication` 时调用 `g_application_quit()`，应用的 `shutdown` 处理器照常运行；没有时关闭应用自己的顶层窗口，`gtk_main()` 随最后一个窗口退出 |

如果应用拒绝退出（例如用户在"是否保存"对话框里点了取消），安装器会一直等到进程退出后再替换应用。

## 更新说明的渲染

`GetUpdateReleaseNotes()` 是 Markdown。渲染只支持常见子集：标题、段落、有序/无序列表、粗体、
斜体、行内代码、代码块、链接。链接点击后用系统浏览器打开；不加载任何远程资源（图片不显示）。
只有 `http`、`https` 和 `mailto` 三种链接会渲染成链接，其它 scheme 只显示文字，免得更新说明里的
一行字让窗口去打开别的东西。

| 平台 | 做法 |
|---|---|
| macOS | Markdown → HTML → `NSAttributedString`（`initWithHTML:`），显示在只读 `NSTextView` 中；导入后统一字体（系统字体 11、标题 12/13.5、代码等宽 10）、颜色和列表缩进，因为 HTML 导入器自带字体、颜色和列表标记 |
| Windows | Markdown → RTF，显示在只读 RichEdit 控件（`msftedit.dll`，系统自带）中；深色时用 `EM_SETBKGNDCOLOR` 与字符格式设置配色 |
| Linux | Markdown → `GtkTextBuffer` 的 tag，显示在只读 `GtkTextView`（包在 `GtkScrolledWindow` 里）中：标题、列表缩进、粗体、斜体、行内代码、代码块各是一个 tag，每个链接是名为 `link-<n>` 的 tag，点击时按 tag 找到地址交给桌面打开 |

Markdown 解析用 md4c（`core/third_party/`，单文件、MIT），HTML/RTF 输出由 dazzle updater 自己实现
（`src/markdown/`）；md4c 自带的渲染器不使用，所以窗口只能渲染上面这个子集。两个平台都不需要 WebView。

## 本地化

窗口文案内置英文和简体中文，跟随系统首选语言，其它语言回退到英文。文案表放在跨平台层
（`src/updater_ui_strings.*`），两个平台共用同一份。自定义文案以后再设计。

## 外观

- **三端共同布局**。以标题栏下的内容区左上角为原点，macOS 用 pt，Windows 用 DIP，
  GTK 用逻辑像素。几何常量集中在 `src/foundation/updater_ui_layout.h`。
  - 以应用图标的可见区域约 52 × 52 为准。图标左边缘与更新说明框、下载量和左侧操作按钮
    对齐，距左侧 20，距顶部 8（Linux 使用独立 `GtkHeaderBar` 时为 20，Omarchy 无 GTK 标题栏时为 12）。标题从 x = 84 开始，
    与图标相距 12，首行字形起点固定在图标上沿下方约 8，让标题与说明或进度条整体靠近图标中心。
    按平台补偿标准图标透明边和字体行首留白，
    自定义图标、字体和像素取整可能造成少量视觉差异。换行和诊断信息只向下扩展。
  - 操作按钮最小宽度为 72，长文案按原生内边距和文字宽度扩展。相邻按钮各自定宽。
  - 标题、说明、诊断信息或进度条按 8 的间距纵向排列。标题区至少与图标等高。
    标题区、更新说明框、复选框和操作行之间各留 12。隐藏的行不留额外间距。
    安装期间隐藏操作按钮，保留操作行高度。右边距和底边距为 20。
- macOS 窗口使用标准 `NSWindow` 和 AppKit 原生控件。三个更新窗口都使用透明标题栏，
  隐去标题栏下方的分割线，内容区仍从标题栏下方开始。手工布局按控件的对齐矩形计算，
  图标画布包含遮罩与阴影的空间。仅在指定主题色时自绘进度条（见“主题色”）。
  - macOS 26 起三个窗口的操作按钮统一使用 `NSControlSizeLarge`，更早的系统使用常规尺寸。
    用 macOS 26 或更新的 SDK 构建时，在 macOS 26 及以上系统中，操作按钮使用 AppKit 的
    Liquid Glass 样式（`NSBezelStyleGlass`）。默认操作突出显示并跟随主题色，其余操作保持中性。
    旧系统或旧 SDK 保留标准圆角按钮。勾选框和更新说明链接保持原有样式。
  - 字体与颜色：窗口标题行 `systemBold`（13 pt 粗体）、其下说明 `smallSystem`（11 pt）、状态文字
    `monospacedDigitSystemFont` 13 pt，均为 `controlTextColor`；错误详情（dazzle updater 自己的）用
    11 pt `secondaryLabelColor`、可选中。窗口与说明框背景是系统的 `windowBackgroundColor` /
    `textBackgroundColor`。默认按钮带 `\r` 键等价符，由 AppKit 画成强调色；状态的"退路"（以后再说/
    跳过/取消）带 `\033`，Esc 等同于按它。应用图标取 `[NSApp applicationIconImage]`。
  - **UpdateAvailableWindow** = `Sparkle/SUUpdateAlert.xib`：`Titled | Closable | Miniaturizable |
    Resizable`，标题隐藏（留给窗口列表与无障碍）、可按背景拖动；内容 532 × 370，最小
    462 × 150。按钮行较宽时，按按钮实测宽度、间距和两侧边距提高最小宽度，避免缩放时重叠。
    标题行至少 52 高，标题和说明相距 8，标题行与说明框相距 12。说明框左右各留 20，
    占用其余高度且不低于 200。勾选框与说明框相距 12。按钮行中跳过此版本靠左，
    其余按钮靠右，间距 12。无更新说明时按实际行高收紧。
  - **UpdateStatusWindow** 使用 `Titled | Closable`，内容宽 400。标题下 8 pt 放进度条或说明。
    标题区下方 12 pt 放按钮行。下载量与按钮共享基线，从 20 起，与按钮至少相距 25。
    总大小未知且首帧为零字节时也为下载量预留位置。复用窗口时同步标题和关闭按钮的可用性。
  - **UpdatePermissionWindow** 使用与状态窗口相同的标题栏，显示“软件更新”。宽 437。
    说明在问题下 8 pt。勾选框和操作行上方各留 12 pt，
    “自动检查”靠右，“不检查”在其左 12 pt。
  - **更新说明** = `Sparkle/SUTextViewReleaseNotesView.m`（Sparkle 用 `NSTextView` 显示 Markdown
    说明的那条路径；不用 WebView）：macOS 12 起由 Foundation 解析 Markdown
    （`-initWithMarkdownString:`），再按它留下的 presentation intent 排版——正文系统字体 13 pt，
    标题为粗体的 1.5/1.3/1.2/1.1 倍、上下各 0.8 em，段落上下各 0.5 em（列表项内的段落只在下方
    0.3 em），列表项每层缩进 1.5 em、Menlo 的"•"或序号后接一个制表位（制表距 1.38 em），代码块
    等宽系统字体、下方 0.25 em；粗体、斜体、行内代码与链接由属性字符串携带、TextKit 绘制（链接
    是 AppKit 默认的链接样式）。macOS 12 以下走 Markdown → HTML → `NSAttributedString`
    （`initWithHTML:`），再改成同样的字号与间距。文本视图 inset 4 × 8、只有竖向滚动条、
    `usesAdaptiveColorMappingForDarkAppearance`；外面的 `NSBox` 为 custom 类型、6 pt 圆角、
    1 pt `separatorColor` 边框、`textBackgroundColor` 填充，内容视图按 5 pt 圆角裁切。
  - 文案也取自 Sparkle：`Sparkle/Base.lproj/Sparkle.strings` 与 `Sparkle/zh_CN.lproj/Sparkle.strings`
    （"Remind Me Later/稍后提醒我"、"Installing update…/正在安装更新…"、"Update Error!/更新错误！"、
    各错误码的整句文案等）。窗口标题：询问自动检查、检查、已是最新、出错为"软件更新"，下载/就绪/安装为"正在更新{应用名}"。
  - 由系统绘制、模块不重做的部分：控件本身、窗口圆角与标题栏、红绿灯、窗口阴影、缩放；缩放时说明框
    跟着窗口伸缩，其余各行贴着自己的边（autoresizing）。
- Windows 的已实现后端使用 WinUI 3，位于 core；以下自绘路线为设计参考：
  - **自绘（模块内）**：Win32 顶层窗口，窗口内的控件（按钮、复选框、进度条、链接）不用 Common Controls，
  而是由 dazzle updater 用 Direct2D + DirectWrite 自绘，外观取 WinUI 3 的 Fluent 规格。Common Controls v6
  在 Windows 11 上是旧式外观，且没有公开的深色模式支持；自绘才能与系统其它部分一致并跟随深浅色。
  - 规格以 microsoft-ui-xaml 的主题资源为准（`Common_themeresources_any.xaml`、
    `Button_themeresources.xaml`、`CheckBox_themeresources.xaml`、`ProgressBar_themeresources.xaml`）：
    按钮高 32、内边距 11,5,11,6、圆角 4，填充 `ControlFillColorDefault`，边框为 `ControlElevationBorder`
    （底边 `ControlStrokeColorSecondary`）；默认按钮用 `AccentFillColorDefault`；复选框 20 × 20、圆角 4，
    未勾选描边 `ControlStrongStrokeColorDefault`；进度条轨道 1、指示条 3；正文 Segoe UI Variable 14px。
  - 强调色取系统强调色；深浅色读 `HKCU\…\Themes\Personalize\AppsUseLightTheme`，收到
    `WM_SETTINGCHANGE`（`ImmersiveColorSet`）时重绘。
  - **WinUI 3 框架版（模块内已实现）**：`core/src/platform/windows/updater_ui_backend_winui3.cpp`
    实现同一个 `UiBackend` seam（与 macOS 的 AppKit、Linux 的 GTK 4 并列），由跨平台状态机、
    `updater_ui_content.cpp` 与 `updater_ui_strings.cpp` 驱动，控件、强调色、深浅色、DPI 与无障碍
    交给框架。`examples/winui3_updater_ui_example/` 退化为薄宿主（只调 C ABI）。
    - **窗口属于宿主的 XAML 线程**：XAML 属于启动 `Application` 的那个线程。首次检查要从
      该线程调用；后端通过探测窗口确认线程，并创建自己的 Win32 消息窗口（`HWND_MESSAGE`）。
      后续调用可来自其它线程。状态机产生的检查结果、下载进度、关闭窗口和退出请求由 core 用
      `PostMessageW` 投递到消息窗口，在宿主已有的消息循环上执行。示例无需定时刷新，也无需
      传入 DispatcherQueue 或跨 C ABI 的 COM 对象句柄。连续等待中的绘制只保留最新一份，
      关闭、退出等动作按队列顺序保留。
    - **尺寸按内容区给**（`AppWindow.ResizeClient` + 每显示器 DPI 缩放），高度按内容实测。
      有更新说明时，内容高度至少为 370，另计 32 DIP 标题栏。按最小宽度下的标题、
      可见的复选框、操作行及至少 200 DIP 的说明框计算所需高度。最小宽度取 462 DIP
      和按钮行加左右边距的较大值。`ResizeClient` 会在请求值上**再加一个系统标题栏**，
      即使内容已经延伸进标题栏，所以按第一次得到的客户区校正一次。
      宿主运行时支持 `IOverlappedPresenter3` 时才设置系统最小尺寸约束。使用 Windows App Runtime
      1.6 的宿主仍按内容计算初始尺寸，检查更新、下载和准备安装窗口均须正常显示。
      三个窗口共用 32 DIP 高的可拖动标题栏和系统关闭按钮。
    - 关闭按钮经 `AppWindow.Closing` 取消后报给状态机（Installing 时不报，窗口关不掉）；Esc 同关闭，
      回车按默认按钮；默认按钮用 WinUI 的 `AccentButtonStyle`，颜色默认取宿主合并的主题资源，
      深色时标题栏按钮的颜色一并设置。更新说明与其它平台一样经 md4c 渲染进 `RichTextBlock`，
      只有 http/https/mailto 成为链接。应用图标取主程序的第一个图标资源，没有时用系统的通用图标。
    - **宿主要声明 DPI 感知**（`app.manifest` 的 `PerMonitorV2`，WinUI 3 模板自带）：否则整个进程按
      100% 渲染后被系统拉伸，窗口是糊的。这是宿主的清单，模块无法替它声明。

- Linux 用 **GTK 4 自己的控件**（`GtkWindow` + `GtkHeaderBar`、`GtkLabel`、`GtkButton`、
  `GtkCheckButton`、`GtkProgressBar`、只读 `GtkTextView`），外观、深浅色、强调色、字体与无障碍
  都由 GTK 和当前主题给出，dazzle updater 只给尺寸和间距：
  - UpdateAvailableWindow：默认 532 × 370，最小 462 × 150，可调整大小；更新说明区域最小高 200 pt、
    6 px 圆角与 1 px 描边（一条 GTK CSS）。
  - UpdateStatusWindow：宽 400，高度由标题区、操作行和边距共同确定，固定大小。
  - UpdatePermissionWindow：宽 437，高按内容。固定窗口的宽度包含左右边距，按钮行可撑宽窗口。
  - 状态窗口的诊断信息与正文左对齐，排在操作行上方。Omarchy 首次映射更新说明窗口时先使用 GTK 自然尺寸，
    映射完成后恢复可调整大小，避免首次显示出现两次换行。
  - 除 Omarchy 外，标题栏使用 GTK 的客户端装饰。状态窗口和询问窗口显示标题，Available 的标题
    只留给窗口列表。询问窗口的关闭按钮跟随桌面布局，桌面未配置关闭按钮时在右侧补上。
  - 强调色与按钮风格默认取主题：默认按钮加 `suggested-action`、同时**把键盘焦点给它**
    （`gtk_widget_grab_focus()`）——GTK 默认把焦点给第一个可聚焦的控件，不这样做的话回车会按到
    "以后再说"，而不是默认按钮；回车由 `gtk_window_set_default_widget()` 承接，Esc 由窗口的按键
    控制器转成"以后再说/取消"。
  - 应用图标取图标主题里**应用 id** 命名的图标，取不到时用主题的更新图标（Adwaita 的
    `software-update-available`），再取不到就是 `dialog-information`：Linux 没有 bundle 里的图标文件。
  - 窗口位置交给合成器：Wayland 不允许客户端设置窗口位置，所以流程里换窗口时新窗口由合成器放置
    （通常居中），而不是像 macOS 那样以旧窗口中心为中心。
  - 应用是 `GtkApplication` 且有活动窗口时，更新窗口设为该窗口的 transient（对话框）：停留在应用窗口
    之上，Hyprland 这类平铺合成器会把它浮动显示而不是平铺成整屏；被替换的旧窗口不作父窗口，新窗口
    继承旧窗口的父窗口。
  - **Omarchy**（Hyprland 桌面，不是 GNOME）只通过 gsettings 告诉 GTK 深色或浅色（Adwaita /
    Adwaita-dark），主题本身的配色 GTK 并不知道，所以一个普通 GTK 4 窗口在 Omarchy 上是 Adwaita
    的灰与蓝，而周围的状态栏、启动器、终端都是主题色。模块直接读 Omarchy 的调色板文件
    `~/.local/state/omarchy/current/theme/colors.toml`（3.x 之前在
    `~/.config/omarchy/current/theme/`），键名按 omarchy-theme-color 的别名顺序解析
    （`background`→`bg`→`color0` 等），缺的派生色按同样的规则补，然后生成一份只作用于本模块窗口的
    CSS（选择器都以 `window.dazzle_updater` 开头，宿主自己的窗口不受影响），**按 Omarchy shell
    自己的控件库来画**（`/usr/share/omarchy/shell`：`Commons/Style.qml`、`Ui/Button.qml`、
    `Ui/Toggle.qml`、`Ui/ToggleSwitch.qml`，以及 `shell.toml` 的 `[controls]`）：
    - 字体：全部用 fontconfig 的 `monospace` 别名（Omarchy 的字体设置写的就是它）、12 px 基准；
      标题行 14 px 粗体、`bright_foreground`，说明 12 px，状态文字 11 px、`dark_foreground`。
    - 控件状态：静止是前景色 4% 的填充加 1 px、40% 的描边；悬停与键盘焦点 8% / 25%；按下 22%；
      "选中"（默认按钮）是 18% 填充、文字为 `accent` 粗体。没有焦点环，焦点就是控件自己的
      填充与描边。按钮高 28 px（内容 14 + 上下各 6 的内边距 + 1 px 边）、左右内边距 10 px。
    - 圆角跟随 Hyprland 的 `decoration:rounding`（`hyprctl getoption`，每个进程问一次，拿不到按 0），
      标准 Omarchy 是 0，即直角。
    - 布尔选项不是勾选框：Omarchy 的控件库里没有勾选框，用的是 **Toggle 行**——整行是一个控件
      （同样的填充与描边，上下内边距 16 px），标签 12 px 粗体靠左，右端一个 42 × 22 的开关
      （`GtkSwitch`）：未选中是 4% 填充、40% 描边、16 px 的旋钮取前景色变暗 1.25 倍；选中是
      18% 填充、无描边、旋钮取前景色；圆角大于 0 时是胶囊，否则是方的；点行内任意处都能切换。
    - 更新说明框用 `dark_background`、同一种描边；链接、进度条用 `accent`，文本选区用 `selection`。
    - 包括首次询问在内的所有窗口都不显示标题栏。由 Hyprland 绘制边框，标题保留在窗口列表中。
      使用合成器的关闭快捷键关闭窗口，与按 Esc 的行为一致。
    - 文件在每次画窗口时重读、变了才换 CSS，所以运行中切换主题会落到下一个窗口。
      `XDG_CURRENT_DESKTOP` 含 GNOME 时不读该文件，GNOME 下的行为不变；
      `DAZZLE_OMARCHY_COLORS=<colors.toml>` 可在任何机器上指定一份调色板，供预览工具使用。
  - 应用是 `GtkApplication` 且有活动窗口时，更新窗口设为该窗口的 transient（对话框）：停留在应用窗口
    之上，Hyprland 这类平铺合成器会把它浮动显示而不是平铺成整屏；被替换的旧窗口不作父窗口，新窗口
    继承旧窗口的父窗口。
- 窗口标题：Permission、Checking、UpToDate、Error 使用“软件更新”，Downloading、Ready、Installing
  使用“正在更新{应用名}”（Sparkle 的 `Updating %@`）。

## 平台可用性

`CheckForUpdates()` 与 `CheckForUpdatesInBackground()` 的注释带 `@note Platform availability:` 块：

| 平台 | 窗口可用性 | 偏好持久化 | 可选依赖、宿主前提与回退行为 | 已验证范围 |
|---|---|---|---|---|
| macOS | ✅ AppKit | ✅ `NSUserDefaults` | `DAZZLE_WITH_UPDATER_UI=OFF` 时排除 AppKit 与偏好实现，窗口返回 `false`，偏好退回内存 | 本机已通过跨平台状态机/文案/偏好单测、`DAZZLE_WITH_UPDATER_UI=OFF` 构建；桌面交互有 `make demo`、`make swiftui-smoke` 与预览工具 |
| Windows | ⚠️ WinUI 3 | ✅ `HKCU` 注册表 | 构建时需检测到 Windows App SDK 1.8 NuGet + `Windows.winmd` + `cppwinrt.exe`（`DAZZLE_WINDOWS_WINUI3_AVAILABLE=ON`），否则退回空后端返回 `false`；运行时要求 WinUI 3 宿主（首次检查在 XAML UI 线程、清单声明 `PerMonitorV2`）；仅缺 WinUI 3 时注册表偏好实现仍保留，显式 `DAZZLE_WITH_UPDATER_UI=OFF` 时退回内存 | 已在 Windows 主机通过偏好持久化/跨进程恢复/语言回退单测（含 WinUI 3 可用与 `DAZZLE_WITH_UPDATER_UI=OFF` 两种构建）与 `updater_ui_backend_winui3.cpp` 编译；桌面交互有 `examples/winui3_updater_ui_example` |
| Linux | ⚠️ GTK 4 | ✅ XDG 配置文件 | 构建时需 `pkg-config` 找到 `gtk4`（`DAZZLE_LINUX_GTK4_AVAILABLE=ON`），运行时要求宿主已初始化 GTK 4 主循环，否则返回 `false`；仅缺 GTK 4 时偏好文件实现仍保留，显式 `DAZZLE_WITH_UPDATER_UI=OFF` 时退回内存 | 仓库已有 `updater_ui_backend_linux.cpp`、`make demo-linux` 与预览工具；需在 Linux 主机执行验证 |
| iOS | ❌ 默认回退 | ❌ 内存默认 | 无平台文件，编译默认实现，入口返回 `false` | 未实现，未在 iOS 验证 |
| Android | ❌ 默认回退 | ❌ 内存默认 | 无平台文件，编译默认实现，入口返回 `false` | 未实现，未在 Android 验证 |
| OHOS | ❌ 默认回退 | ❌ 内存默认 | 无平台文件，编译默认实现，入口返回 `false` | 未实现，未在 OHOS 验证 |

❌ 的平台返回 `false`，不显示任何东西。裁掉模块的构建（`-DDAZZLE_WITH_UPDATER_UI=OFF`）排除所有
`platform/<os>/updater_ui_*`、Markdown 渲染器（`src/markdown/` 与 `third_party/md4c`）和平台 UI 库，
由 `updater_ui_backend_default.cpp` 与 `updater_ui_preferences_default.cpp` 接管，同时保留跨平台状态机、
文案表与全部 C ABI 符号，所以应用不需要为"这个平台没有界面"和"这个构建没有界面"分别写代码。

## 实现分层

```
src/updater_ui.h / .cpp          公共类：只是 facade，转发给下面这一份状态机
src/updater_ui_runner.h / .cpp   状态机与工作线程：决定下一个状态、调 Updater、让 backend 画
src/updater_ui_content.h / .cpp  状态 → 窗口内容（窗口、文案、按钮、控件）的纯函数
src/updater_ui_strings.h / .cpp  文案表（en、zh-Hans）+ {0} 占位符替换
src/updater_ui_state.h           UiState、UiEvent、UiContent、UiBackend 接口（内部）
src/updater_ui_port.h / .cpp     Updater 的动作与 getter，藏在接口后面（测试替身）
src/markdown/                    md4c 之上的 HTML 输出（Windows 的 RTF 同目录，随其实现）
src/foundation/updater_ui_backend.h + _default.cpp        窗口缝的声明与空实现
src/foundation/updater_ui_preferences.h + _default.cpp    偏好缝的声明与内存实现
src/platform/<os>/updater_ui_backend_<os>.*               两个窗口、窗口切换、退出应用
src/platform/<os>/updater_ui_preferences_<os>.*           用户偏好的读写与系统首选语言
src/platform/linux/updater_ui_notes_linux.*              Markdown → GtkTextBuffer 的 tag（GTK 自己的文本控件没有标记语言）
```

- 状态机在跨平台层：它决定"下一步调用 Updater 的哪个方法、显示哪个状态"，平台层只负责
  "把这个状态画出来"和"把按钮点击报回来"。状态属于哪个窗口是固定的（见上表），由平台层据此
  选择窗口，状态机不需要知道窗口的存在。这样两个平台的流程行为保证一致。
- 窗口缝是一条返回对象的缝：`GetUiBackend()` 是内部自由函数，返回一个只有一个实例的
  `UiBackend`，因为窗口要活过一次调用。它是内部接口，公共类不携带它（见 [README.md](README.md)
  的分层规则）。接口大致为 `Draw(content)`、`Hide()`、`BringToFront()`、`QuitApplication()`，
  以及把按钮事件回传给状态机的 `SetEventSink`。实现**不得**在 `Draw`/`Hide` 里回调 sink：
  状态机这时持有自己的锁。
- 平台界面放进 `platform/<os>/updater_ui_backend_<os>`；没有该文件的平台编译跨平台默认实现，
  两个 `CheckForUpdates*()` 直接返回 false，所以没有界面实现的平台（今天：iOS、Android、OHOS，
  以及没找到 GTK 4 或裁掉界面的 Linux 构建）不需要任何文件。
  `-DDAZZLE_WITH_UPDATER_UI=OFF` 把平台目录里的 `updater_ui_*` 从构建里剔除，于是同一个默认实现
  接管——"这个平台没有界面"和"这个构建没有界面"是同一段代码。跨平台的状态机、文案、内容组装和
  C ABI 始终编译，所以两种构建导出的符号相同。
- macOS 的窗口这一份按 ARC 编译（`-fobjc-arc`，只对这两个文件设置）；库的其余 ObjC++ 部分仍是
  手动管理。
- 链接依赖：macOS 在 `DAZZLE_WITH_UPDATER_UI=ON` 时增加 `-framework AppKit`；Windows 在
  `DAZZLE_WITH_UPDATER_UI=ON` 时链接 `advapi32`（注册表偏好存储），且在 `DAZZLE_WINDOWS_WINUI3_AVAILABLE=ON`
  时生成 C++/WinRT 投影并链接 `windowsapp`、Windows App SDK 组件库以及 `user32`、`gdi32`；Linux 在
  `DAZZLE_WITH_UPDATER_UI=ON` 且 `DAZZLE_LINUX_GTK4_AVAILABLE=ON` 时链接 `PkgConfig::GTK4`。`DAZZLE_WITH_UPDATER_UI=OFF`
  时上述 UI 框架、注册表存储与 `md4c` 均不参与编译和链接。
- 模块自己的线程：一条工作线程按队列跑 Updater 的阻塞动作（同时只有一个），下载期间它不阻塞
  等待，而是每 100 ms 把进度画一次；平台层再把每次绘制投递到自己的 UI 线程（macOS 主线程）。

## 落地步骤

前提：[updater.md](updater.md) 的对应平台 HTTP 与系统缝已完成。

1. ✅ 跨平台层：状态机（含独立版下载安装与商店版打开商店分支）、文案表与主题色校验，均由
   `core/tests/updater_ui_test.cpp` 与 `core/tests/updater_ui_content_test.cpp` 单元测试覆盖。
2. ✅ Markdown 渲染：macOS 使用 `src/markdown/markdown_html.cpp`（有 `markdown_test.cpp` 单测）与
   Foundation Markdown 排版；Windows 在 WinUI 3 后端内直接经 `md4c` 渲染进 `RichTextBlock`；Linux 在
   `updater_ui_notes_linux.cpp` 经 `md4c` 渲染进 `GtkTextBuffer`。
3. ✅ `updater_ui.h` 加入 `API_HEADERS`，`./codegen` 生成 C ABI 与五种语言绑定；
   `DAZZLE_WITH_UPDATER_UI=OFF` 构建与两条缝的默认实现已在 macOS 实测通过。
4. ✅ macOS 实现：`updater_ui_backend_macos.mm`、`updater_ui_preferences_macos.mm`（含单测
   `updater_ui_preferences_macos_test.mm`）、`core/tools/updater_ui_preview/` 与
   `core/examples/updater_ui_example/demo.sh`（`make demo`）。
5. ✅ Windows 偏好与界面：`platform/windows/updater_ui_preferences_windows.cpp`（`HKCU` 注册表偏好与 Win32 MUI 系统首选语言，含单测与跨进程测试 `updater_ui_preferences_windows_test.cpp`）和 `platform/windows/updater_ui_backend_winui3.cpp`（WinUI 3 窗口与宿主 XAML 线程调度）与 `examples/winui3_updater_ui_example/` 均已落地。
6. ✅ Linux 界面：`platform/linux/updater_ui_backend_linux.cpp`、`updater_ui_notes_linux.*`、
   `updater_ui_preferences_linux.cpp`、预览工具与 `examples/updater_ui_example/demo_linux.sh`（`make demo-linux`）
   均已落地，需在具备 GTK 4 的 Linux 主机执行验证。
7. ✅ 桌面示例：`core/examples/updater_ui_example`（macOS / Linux）、`examples/swiftui_updater_example`、
   `examples/winui3_updater_ui_example`、`examples/mygo_updater_example` 与 `examples/flutter_updater_example`。
