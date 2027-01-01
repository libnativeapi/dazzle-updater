# Updater API

`Updater` 从数据源找到新版本，下载并校验，交给安装器替换应用。本文档规定它的
范围、结构、接口签名和行为；实现落地后，各方法的用法以 `core/src/*.h` 的 Doxygen 注释为准。

## 目标与边界

Updater 让桌面应用（macOS、Windows、Linux）完成完整的一轮独立更新，或引导商店分发版前往对应应用商店：

```
查询数据源 → 发现新版本 → 展示版本与更新说明 → 下载（带进度、可取消）→ 校验签名 → 安装并重启（或打开应用商店）
```

Updater 不带 UI。界面（提示框、进度条、"重启以更新"按钮）由应用用自己的 UI 框架画，
Updater 只提供状态和动作。不想自己画界面的应用可以用内置的 [UpdaterUI](updater-ui.md)。

**暂不包含**（后续再设计）：Sparkle appcast 兼容（独立模块，见下）、应用自定义
source、定时自动检查、增量更新、分阶段发布、强制更新、事件回调、
移动端的下载与安装。

## 结构：Updater 与 source 分离

```
                ┌────────────────────┐
  应用 ───────▶ │ Updater            │  版本信息的展示、下载、签名校验、安装、状态与互斥
                └─────────┬──────────┘
                          │ FindUpdate(query) → Release
                ┌─────────┴──────────┐
                │ UpdateSource       │  内部接口：数据从哪来、什么格式、怎么选版本
                └─────────┬──────────┘
             ┌────────────┴─────────────┐
    ReleaseIndexSource           AppcastSource (后续模块)
    读取 releases.json           读取 Sparkle appcast
```

- **Updater** 不认识任何数据格式，也不持有数据源地址（原来的 `SetFeedUrl()` 删除）。
  它只处理一个与格式无关的 `Release`：版本、说明、下载地址、签名、安装包格式。
- **Source** 负责"数据从哪来、如何解析、哪个条目适用于本机、版本怎么比"。每种格式的
  语义（例如 Sparkle 的 `sparkle:os`、版本比较算法）完全封闭在自己的 source 里，不渗入 Updater。
- 每个 source 是一个独立模块：自己的头文件、自己的单例、自己的配置项
  （`ReleaseIndexSource::SetUrl()`、日后的 `AppcastSource::SetUrl()`）。
- 目前只有 `ReleaseIndexSource`，读取 dazzle updater 自有的 release index（JSON），格式见 [release-index.md](release-index.md)。

Sparkle 兼容层以后作为 `AppcastSource` 模块加入，并可用 CMake 选项
（如 `DAZZLE_WITH_APPCAST`）裁掉。它不改动 Updater 的任何接口。

命名：数据源抽象叫 source，与 Velopack 的 `IUpdateSource`、go-selfupdate 的 `Source` 一致；
具体 source 以所读的格式命名（`ReleaseIndexSource`、`AppcastSource`）。自有格式叫 release index，
不叫 manifest（在 Windows、Android、OHOS、Web 上 manifest 都指应用自身的描述文件），
也不叫 feed（避免沿用 appcast 的概念）。

## 核心决定：同步阻塞的动作

三个动作 `CheckForUpdates()`、`DownloadUpdate()`、`InstallUpdate()` 都是**阻塞调用**，
在调用方所在线程上跑完才返回；结果通过返回值和随后的 getter 读取。

理由：

1. **生成器现在就能生成。** 只用到 `bool`、`int64_t`、`double`、`std::string`，
   不需要给 codegen 增加回调、枚举或结构体支持，四种语言的 binding 同时可用。
2. **core 里没有自己的线程。** 不需要解决"回调在哪个线程触发"这个在每个 binding 里都
   不同的问题（Dart isolate、C# SynchronizationContext、Rust Send）。
3. **异步交给宿主语言。** 调用方自己选线程：Dart `Isolate.run`、C# `Task.Run`、
   Rust `std::thread::spawn`。以后 binding 可在其上手写 `Future`/`Task` 包装，core API 不变。

`GetDownloadProgress()` 和 `CancelDownload()` 可在**任意其它线程**调用，UI 线程用定时器轮询进度。

事件回调等 codegen 支持函数指针后再加，届时是对现有 API 的补充，不是替换。

## 公共接口

### ReleaseIndexSource（`src/release_index_source.h`）

```cpp
class ReleaseIndexSource {
 public:
  static ReleaseIndexSource& GetInstance();

  // release index 文件的地址，例如 "https://example.com/myapp/releases.json"；"" 清除。
  void SetUrl(const std::string& url);
  std::string GetUrl() const;

  // 索引请求的 Accept-Language 头（如 "zh-Hans"、"zh-Hant"、"en-US"）；"" 恢复平台默认。
  // 拒绝包含换行、控制字符或非 ASCII 的非法输入（保留原值）。仅作用于索引请求，安装包下载不继承。
  // 若未来支持通用自定义请求头，显式设置的 Accept-Language 优先级高于通用同名请求头。
  void SetAcceptLanguage(const std::string& accept_language);
  std::string GetAcceptLanguage() const;
};
```

这个模块是纯跨平台的：解析、条目选择和版本比较都在 `src/` 里，HTTP 走
`src/foundation/http.h`（平台实现在 `platform/<os>/http_<os>.*`），所以它不声明 `Impl`，
也不需要 `platform/<os>/release_index_source_<os>` 文件。

生成的 C ABI 为 `dazzle_release_index_source_set_url()` 等；binding 中为
`ReleaseIndexSource.instance.url`（Dart）、`ReleaseIndexSource::instance().set_url()`（Rust）、
`ReleaseIndexSource.Instance.Url`（C#）。

### Updater（`src/updater.h`）

#### 配置

```cpp
// 使用哪个 source，按名字选择。默认 "release-index"；日后 Sparkle 兼容模块注册为 "appcast"。
// 名字未注册时，CheckForUpdates() 返回 false。
void SetSource(const std::string& name);
std::string GetSource() const;

// 当前应用的版本，交给 source 与数据源中的版本比较。
// 默认值取自平台：macOS/iOS 为主 bundle 的 CFBundleShortVersionString，Windows 为主程序
// VERSIONINFO 的 ProductVersion，其它平台为 ""。SetCurrentVersion("") 恢复默认。
void SetCurrentVersion(const std::string& version);
std::string GetCurrentVersion() const;

// 仅 TestFlight 可选。同版本比较 + 后的点分数字，默认关闭，见 release-index.md。
void SetTestFlightBuildComparisonEnabled(bool enabled);
bool IsTestFlightBuildComparisonEnabled() const;

// 校验安装包签名的 Ed25519 公钥，Base64 编码（32 字节）。商店分发仅检查和打开商店时可不设置。
void SetPublicKey(const std::string& public_key);
std::string GetPublicKey() const;

// 发布渠道："stable"（默认）、"beta"、"dev"；"" 恢复 "stable"。
void SetChannel(const std::string& channel);
std::string GetChannel() const;

// 当前构建的分发平台："standalone"（默认）、"appstore"、"msstore"、"testflight" 或 "apple-auto"。
void SetDistribution(const std::string& distribution);
std::string GetDistribution() const;
std::string GetResolvedDistribution() const;  // 非阻塞，尚未识别时为空
std::string ResolveDistribution() const;     // 可选，阻塞识别，不请求索引
void SetTestFlightInviteCode(const std::string& code);
std::string GetTestFlightInviteCode() const;

// 宿主配置的商店应用 ID（优先级高于 SetStoreUrl() 与索引字段）；"" 清除。
void SetStoreAppId(const std::string& app_id);
std::string GetStoreAppId() const;

// 宿主配置的可信商店链接（SetStoreAppId() 为空时生效，优先级高于索引字段）；"" 清除。
void SetStoreUrl(const std::string& url);
std::string GetStoreUrl() const;
```

macOS 的 `apple-auto` 只用于宿主配置。检查在请求索引前通过 Security 框架验证当前进程
的 Apple 分发签名，核对签名标识与主 bundle ID。要求 Apple 信任锚及唯一匹配的分发证书扩展，
分别见 [TN3127](https://developer.apple.com/documentation/technotes/tn3127-inside-code-signing-requirements)
的 Mac App Store 条件和 [Apple WWDR CPS 第 4.11.16 节](https://images.apple.com/certificateauthority/pdf/Apple_WWDR_CPS_v1.24.pdf#page=37)
的 TestFlight 标记。收据文件名、开发沙盒和 Xcode 模拟环境均不能作为来源证明。
并发识别共享一次验证，仅成功结果在进程内缓存。宿主可在工作线程调用 `ResolveDistribution()`
预先获取更新日志所需的分发平台，也可在检查后读取 `GetResolvedDistribution()`。

识别成功后，渠道保持不变。App Store 只用 `SetStoreAppId()` 配置的商品 ID，TestFlight
只用 `SetTestFlightInviteCode()` 配置的邀请码。检查前校验对应目标，缺失或无效时报
`invalid-store-target`，不请求索引。提示窗口绑定本次检查的目标，忽略通用商店链接和索引目标。
显式分发配置保持原有选择和跳转规则。

Sparkle 的 EdDSA 签名同样是对安装包字节的 Ed25519 签名，所以同一把密钥以后在两种
source 下都能用。

#### 检查

```cpp
// 通过当前 source 查询数据源，找出适用于本机且比 GetCurrentVersion() 新的最高版本。
// 返回 true 表示查询完成（无论是否有更新）；false 表示失败，原因见 GetErrorMessage()。
bool CheckForUpdates();

// 最近一次成功查询是否发现了更新。
bool IsUpdateAvailable() const;

// 发现的更新的信息。IsUpdateAvailable() 为 false 时均返回 "" / 0。
std::string GetUpdateVersion() const;
std::string GetUpdateDisplayVersion() const;      // 缺省时同 GetUpdateVersion()
std::string GetUpdateChannel() const;             // "stable" | "beta" | "dev"
std::string GetUpdateDistribution() const;        // "standalone" | "appstore" | "msstore" | "testflight"
std::string GetUpdateAction() const;              // "install" | "open-store"
std::string GetUpdateStoreUrl() const;            // 商店更新已校验的官方页面链接；独立版或无效时为 ""
std::string GetUpdateReleaseNotes() const;        // Markdown
std::string GetUpdateReleaseNotesUrl() const;
int64_t GetUpdateSize() const;                    // 安装包字节数；未知或商店更新为 0
```

更新说明统一为 Markdown：release index 直接给 Markdown；日后 AppcastSource 负责把
appcast 里的 HTML 转换过来（或只提供 `GetUpdateReleaseNotesUrl()`），Updater 对外只有一种格式。

每次调用 `CheckForUpdates()` 都先清空上一次的结果，包括已下载的文件。

#### 下载

```cpp
// 下载发现的更新到 dazzle_updater 的缓存目录，并用 GetPublicKey() 校验签名。
// 返回 true 表示文件已下载且签名有效；false 见 GetErrorMessage()（含被取消）。
bool DownloadUpdate();

// 下载进度 0.0–1.0；总大小未知时为 -1.0；未在下载时为 0.0。任意线程可调用。
double GetDownloadProgress() const;

// 已接收字节数（含断点续传恢复的本地字节）；总大小未知时仍持续增长。任意线程可调用。
int64_t GetDownloadedBytes() const;

// 中止进行中的 DownloadUpdate()，使其返回 false。任意线程可调用；没有下载时什么都不做。
void CancelDownload();

// 已下载并通过校验的更新是否就绪、可以安装。
bool IsUpdateDownloaded() const;
```

**签名是强制的。** 未设置公钥、`Release` 没有签名、或签名不匹配，`DownloadUpdate()`
都返回 false 并删除临时文件。更新器是远程代码执行的通道，不提供关闭校验的开关。

**缓存隔离与跨进程互斥：**
- 下载文件按应用身份（macOS 为 `CFBundleIdentifier` 或可执行路径，Windows/Linux 为规范化可执行路径）与目标资产指纹（版本、渠道、分发平台、系统、架构、格式、URL、签名）隔离存放在 `<DownloadDirectory()>/apps/<app-scope>/assets/<asset-key>/` 下，不同应用或不同版本下载同名安装包互不影响。
- 下载先写入 `.part` 临时文件，通过 64 KiB 流式 Ed25519 验签（常数级峰值内存）与 SHA-512 计算后原子移动至正式文件名并写入 `staged.json` 元数据（记录实际网络传输量 `bytesTransferred`、是否续传 `resumed` 与尝试次数 `attempts`）；同一应用的多进程通过操作系统文件锁（POSIX `flock` / Windows `LockFileEx`）互斥，争用时直接返回 `busy`，进程异常退出时由操作系统自动释放锁。
- **断点恢复与有限退避重试：**
  - 仅在服务端显式支持 `Accept-Ranges: bytes` 且提供强资源标识（强 `ETag` 或 `Last-Modified`）时才发送 `Range` / `If-Range` 续传；支持 HTTP `206` 续传、`200` 资源变化回退全量、`416` 越界重置重下及跨进程重启续传，完成后始终校验整包 Ed25519 签名。
  - 仅对可恢复网络错误（连接中断、提前 EOF、HTTP 408/429/5xx）做有限次指数退避重试（默认最多 3 次，等待期间可被 `CancelDownload()` 立即打断）；取消、签名失败、永久 4xx、磁盘空间不足与权限错误立即停止不重试。
  - 下载/续传前对缓存目录所在卷执行磁盘空间预检，不足时返回 `disk-space`（写入遇到 `ENOSPC`/`ERROR_DISK_FULL` 同样返回 `disk-space`）；启动下载前自动清理超过 7 天且未被其他存活实例占用的过期 `.part`/`.part.meta`/`.tmp` 文件。
- 正在等待安装的实例对已验签资产目录持有共享锁（`asset.lock`），并发清理只删除无进程占用的过期资产和残留 `.part` 文件，不会删除其他实例仍在使用的安装包。

**安装前复验：** `InstallUpdate()` 在移交平台安装器前先获取应用级跨进程锁，并复核当前应用身份与安装目标、待用包文件、`staged.json` 元数据、文件 SHA-512 摘要与 Ed25519 签名；缺失返回 `package-missing`，内容变化或公钥/签名不匹配返回 `signature`，目标变化或元数据不匹配返回 `target-mismatch`，均停止移交并清除已就绪状态。

#### 安装

```cpp
// 启动安装已下载的更新。返回 true 后，调用方应尽快退出进程：
// 安装器会等待本进程退出，然后替换应用并重新启动它（Windows 上由安装程序自己决定是否启动）。
// 返回 false 表示没有启动安装，应用照常运行，原因见 GetErrorMessage()。
bool InstallUpdate();

// 在新进程启动时核实上一次安装移交的结果，并消费对应的持久化记录：
// 返回 "none" | "pending" | "confirmed" | "handoff-failed" | "unknown"。
std::string VerifyLastInstall();
std::string GetLastInstallStatus() const;
std::string GetLastInstallFromVersion() const;
std::string GetLastInstallTargetVersion() const;
std::string GetLastInstallErrorCode() const;
std::string GetLastInstallErrorMessage() const;

// 打开商店更新对应的应用商店或 TestFlight 页面。要求 IsUpdateAvailable() 为 true 且
// GetUpdateAction() 为 "open-store"。优先使用宿主配置的 StoreAppId/StoreUrl，再回退到索引中
// 可信的目标；先尝试原生商店 URI，打不开时回退到同一应用的官方 HTTPS 页面。禁止任意 URI、
// 下载或调用安装器；打开后不标记为已安装。
bool OpenUpdateStore();
```

**安装移交记录与下一次启动核实：**
- `InstallUpdate()` 保持原有阻塞返回语义（`true` 仅表示安装包复验通过并已成功移交给平台安装器，`false` 表示复验失败或安装器未能启动），并在释放应用锁前按应用隔离持久化 `<DownloadDirectory()>/apps/<app-scope>/install_handoff.json`，保存原版本（`fromVersion`）、预期目标版本（`targetVersion`）、移交状态、错误码与错误说明。
- 移交前先写入 `pending`（避免外部安装器抢先完成），若安装前复验或启动平台安装器失败则覆写为 `handoff-failed` 并附带对应的错误码与错误说明；同一进程内后续调用 `VerifyLastInstall()` 直接返回当前进程记录的状态（仍保持 `pending` 在磁盘上），不会提前消费记录。
- 宿主在下次启动时调用 `VerifyLastInstall()`，比对当前实际运行版本（`GetCurrentVersion()`）与记录的目标版本，并将已核实的结果从磁盘移除，确保第三次启动返回 `none`、不重复通知；同一启动周期内重复调用返回已缓存的结果：

| 状态 | 含义 |
|---|---|
| `none` | 当前应用没有待核实的安装移交记录（或上次结果已在前一次启动消费）。 |
| `pending` | 待确认：当前进程刚完成 `InstallUpdate()` 移交（或同应用另一实例正持有更新锁执行安装），等待退出替换与下次启动核实。 |
| `handoff-failed` | 移交失败：上次 `InstallUpdate()` 在安装前复验或启动平台安装器阶段失败；`GetLastInstallErrorCode()` 与 `GetLastInstallErrorMessage()` 返回失败原因。 |
| `confirmed` | 已确认：新启动的进程实际运行版本达到或高于预期目标版本（若目标与原版本仅构建号不同，例如 `1.0.0+25` → `1.0.0+26`，要求新启动的构建号也达到或匹配目标）。 |
| `unknown` | 结果未知：上次记录了 `pending` 移交，但新启动的进程仍运行旧版本或版本号不可解析。 |

- **外部安装器没有退出码时的语义**：Windows 的 `exe`/`msi` 经 `ShellExecuteExW` 脱离启动、macOS/Linux 的脱离式辅助脚本在宿主退出后异步替换，均无法向已退出的宿主进程回传退出码。因此 `InstallUpdate()` 返回 `true` 只代表移交成功（`pending`），绝不推断安装成功；若用户取消外部安装器、安装器中途退出未替换文件、或旧版被重新拉起，下一次启动 `VerifyLastInstall()` 检测到运行版本未达目标，统一报告 `unknown` 而非误报 `confirmed`。
- 在 `-DDAZZLE_STORE_ONLY=ON` 商店构建中，上述六个入口保留 ABI 桩并始终返回 `"none"` / `""`，不编入任何缓存或安装器代码。

dazzle updater 不替应用退出：各 UI 框架有自己的退出流程（保存文档、关闭窗口），由应用在
`InstallUpdate()` 返回 true 后自行调用。

| 平台 | 安装包格式（`Release::format`） | 做法与前提 |
|---|---|---|
| macOS | `zip`，内含恰好一个 `.app` | 解压到临时目录，确认新包的 `CFBundleIdentifier` 与当前一致；要求应用父目录可写且未处于 App Translocation；启动脱离的辅助进程，等当前 pid 退出后替换 `.app` 并 `open` 新版本 |
| Windows | `exe`、`msi` | 通过 `ShellExecuteExW` 以 `installerArguments` 启动外部安装程序（`msi` 经 `msiexec /i`）；外部安装程序负责替换文件、权限提升（UAC 取消报 `permission`）及决定是否重启应用 |
| Linux | `zip`，内含恰好一个顶层目录 | 用系统 `unzip` 解压到临时目录，确认顶层目录内存在与当前 `/proc/self/exe` 同名的可执行文件；要求应用所在目录的父目录可写；启动脱离的辅助脚本等本进程退出后替换目录并重新启动，失败时回滚旧目录 |

#### 错误

```cpp
// 最近一次失败的动作的错误说明（英文，供日志和展示）；最近一次动作成功时为 ""。
std::string GetErrorMessage() const;

// 最近一次失败的动作的错误码，供界面按原因取本地化文案；最近一次动作成功时为 ""。
std::string GetErrorCode() const;
```

错误码是稳定的字符串，新增错误码不改变已有错误码的含义：

| 错误码 | 含义 | 可能出现在 |
|---|---|---|
| `busy` | 另一个动作进行中，或同一应用的另一个实例正在执行更新 | 全部 |
| `unsupported-platform` | 本平台不支持该动作 | 全部 |
| `no-update` | 顺序不对：没有可下载的更新，或没有已下载的更新 | 下载、安装 |
| `unknown-source` | `SetSource()` 指定的名字没有注册 | 检查 |
| `invalid-version` | 当前版本不符合版本号语法 | 检查 |
| `invalid-channel` | `SetChannel()` 指定了不支持的渠道 | 检查 |
| `unknown-distribution` | 自动识别无法验证 Apple 安装来源，不请求索引，可重试 | 检查 |
| `invalid-distribution` | `SetDistribution()` 指定了不支持的分发平台 | 检查 |
| `network` | 无法连接、超时、HTTP 错误 | 检查、下载 |
| `invalid-index` | 数据源格式不正确或 `schema` 不受支持 | 检查 |
| `unsupported-format` | 发现兼容平台与系统的新版本，但所有匹配安装包格式均不受本机安装器支持 | 检查 |
| `signature` | 未设置公钥、没有签名、签名不匹配，或安装前复验发现包内容变化 | 下载、安装 |
| `package-missing` | 安装前复验发现已下载的待用包已丢失 | 安装 |
| `target-mismatch` | 安装前复验发现应用身份、安装目标或待用包元数据不匹配 | 安装 |
| `disk-space` | 缓存目录可用磁盘空间不足以完成下载 | 下载 |
| `cancelled` | 被 `CancelDownload()` 中止 | 下载 |
| `permission` | 没有权限写入或替换应用 | 安装 |
| `app-location` | 应用在只读、临时或被系统转移（App Translocation）的位置运行 | 安装 |
| `installer` | 解压或启动安装器失败 | 安装 |
| `invalid-store-target` | 商店目标缺失、格式非法或指向不可信域名/协议 | 自动识别后的检查、打开商店 |
| `store-open` | 原生商店与官方 HTTPS 页面均无法打开 | 打开商店 |

字符串而不是枚举，原因与 `SetSource()` 相同：codegen 目前不支持枚举。

不叫 `GetLastError`，避免与 Win32 的同名函数混淆。

## 线程与状态

- 所有方法线程安全。
- 三个动作互斥：一个动作进行中时调用另一个（或同一个），立即返回 false，
  `GetErrorMessage()` 为 `"another operation is in progress"`。
- 顺序约束：`DownloadUpdate()` 要求 `IsUpdateAvailable()`，`InstallUpdate()` 要求
  `IsUpdateDownloaded()`，否则返回 false。
- 查询进行中修改 source 或其配置，不影响本次查询。
- 查询与下载状态只在内存里，进程重启后需要重新检查；安装移交记录按应用持久化在缓存目录的 `install_handoff.json` 中，并在下一次启动调用 `VerifyLastInstall()` 后消费清除。

典型用法：

```cpp
dazzle_updater::ReleaseIndexSource::GetInstance().SetUrl("https://example.com/myapp/releases.json");

auto& updater = dazzle_updater::Updater::GetInstance();
updater.SetPublicKey("pfIShU4dEXqPd5ObYNfDBiQWcXozk7estwzTnF9BamQ=");

// 在后台线程：
if (updater.CheckForUpdates() && updater.IsUpdateAvailable()) {
  // 回到 UI 线程展示 GetUpdateDisplayVersion() / GetUpdateReleaseNotes()，
  // 用户确认后再到后台线程：
  if (updater.DownloadUpdate() && updater.InstallUpdate()) {
    // 通知 UI 线程退出应用
  }
}
```

## 内部接口：UpdateSource

不在 `API_HEADERS` 里，codegen 不读取，不进入任何 binding。暂不向应用开放自定义 source。

```cpp
// src/update_source.h

// 与格式无关的一个版本。source 把自己格式里的条目转换成它。
struct Release {
  std::string version;
  std::string display_version;
  std::string channel;              // "stable" | "beta" | "dev"
  std::string distribution;         // "standalone" | "appstore" | "msstore" | "testflight"
  std::string action;               // "install" | "open-store"
  std::string release_notes;        // Markdown
  std::string release_notes_url;
  std::string download_url;
  int64_t size = 0;
  std::string signature;            // Ed25519，Base64
  std::string format;               // "zip" | "exe" | "msi"
  std::string installer_arguments;
  std::string store_app_id;
  std::string store_url;
};

// 本机信息，由 Updater 填好交给 source。
struct UpdateQuery {
  std::string current_version;
  std::string platform;             // "macos" | "windows" | "linux" | "ios" | "android" | "ohos"
  std::string arch;                 // "x64" | "arm64" | "x86"
  std::string system_version;       // 如 "14.5"、"10.0.22631"
  std::string channel = "stable";           // "stable" | "beta" | "dev"
  std::string distribution = "standalone";  // "standalone" | "appstore" | "msstore" | "testflight"
  std::vector<std::string> supported_formats;  // 平台安装器支持的格式，如 {"zip"} 或 {"exe", "msi"}
  bool automatic_apple_store = false;
  bool compare_testflight_builds = false;
};

class UpdateSource {
 public:
  virtual ~UpdateSource() = default;
  // 查询数据源。返回 true 表示查询完成：找到时 *found = true 并填好 *release。
  // 返回 false 时把原因写入 *error，并把上表的稳定错误码写入 *error_code；
  // Updater 原样上报 *error_code（只有 source 知道自己的格式为什么失败）。
  // 在调用 CheckForUpdates() 的线程上执行。
  virtual bool FindUpdate(const UpdateQuery& query, Release* release, bool* found,
                          std::string* error, std::string* error_code) = 0;
};

// 按名字注册，供 Updater::SetSource() 选择。各 source 模块在静态初始化时注册自己。
void RegisterUpdateSource(const std::string& name, UpdateSource* source);

// 按名字取回已注册的 source，没有时为 nullptr。
UpdateSource* FindUpdateSource(const std::string& name);
```

跨平台层还包括两个可单独测试的模块：版本比较（`src/version.h`，见
[release-index.md](release-index.md) 的"版本号"）和 release index 的解析与选择
（`src/release_index_parse.h`，输入 JSON 文本，不碰网络）。

source 需要的 HTTP 能力由内部的 `src/foundation/http.h` 提供（平台实现放在
`platform/<os>/http_<os>.*`），Updater 下载安装包也用它。

## 平台可用性

动作类方法的注释带 `@note Platform availability:` 块。下表按当前代码与 `core/src/CMakeLists.txt` 的实际编译结果列出六个平台的能力、可选依赖、安装包格式与已验证范围：

| 平台 | 检查 | 下载 | 安装（安装包格式） | 打开商店 | HTTP 实现与可选依赖 | 已验证范围 |
|---|---|---|---|---|---|---|
| macOS | ✅ | ✅ | ✅（`zip` 含单个 `.app`） | ✅（LaunchServices / `CoreServices`） | `NSURLSession`（无额外可选依赖）；安装要求父目录可写且非 App Translocation | 本机已通过 `make test`（单元测试、`dazzle_updater_macos_install_e2e`、`test_server.py`、五种语言绑定）及 `-DDAZZLE_WITH_UPDATER_UI=OFF` 构建；另有桌面交互脚本 `make demo` / `make swiftui-smoke` |
| Windows | ✅ | ✅ | ✅（`exe`、`msi` 外部安装器） | ✅（`ShellExecuteExW`） | WinHTTP（链接 `winhttp`、`version`、`shell32`）；安装替换与重启由外部安装器负责 | 已实现源码与 `examples/winui3_updater_ui_example`；需在 Windows 主机编译验证，目前 `core/tests/` 尚无 Windows 自动安装 E2E 脚本 |
| Linux | ⚠️ | ⚠️ | ✅（`zip` 含单个应用目录） | ✅（`xdg-open` 打开 HTTPS） | `libcurl`（经 `pkg-config` 探测，`DAZZLE_LINUX_HTTP_AVAILABLE`）；缺失时退回默认实现，检查与下载返回 false；安装需要系统 `unzip` 与应用父目录可写 | 仓库提供单测、`core/tests/linux_install_e2e.sh`（`dazzle_updater_linux_install_e2e`）、`make demo-linux` 与预览工具；需在 Linux 主机执行验证 |
| iOS | ❌ | ❌ | ❌ | ❌ | 暂无 `platform/ios/` 实现，编译跨平台默认实现（`foundation/*_default.cpp`）；规划为 `NSURLSession` 仅检查 + 商店跳转 | 尚未实现，未在 iOS 验证 |
| Android | ❌ | ❌ | ❌ | ❌ | 暂无 `platform/android/` 实现，编译跨平台默认实现（`foundation/*_default.cpp`） | 尚未实现，未在 Android 验证 |
| OHOS | ❌ | ❌ | ❌ | ❌ | 暂无 `platform/ohos/` 实现，编译跨平台默认实现（`foundation/*_default.cpp`） | 尚未实现，未在 OHOS 验证 |

❌ 的平台（以及缺少 `libcurl` 时的 Linux 检查/下载）返回 `false`，`GetErrorCode()` 为 `"unsupported-platform"`，`GetErrorMessage()` 为 `"not supported on this platform"`。

macOS 可用 `-DDAZZLE_STORE_ONLY=ON` 构建[商店版](../core/README.md#macos-store-builds)。
只允许 `appstore`、`testflight` 和解析到这两者的 `apple-auto`，未设置分发平台或配置为其他值时，发起请求前返回
`invalid-distribution`。索引和商店跳转仍可用，自动下载始终禁用，下载与安装入口保留 ABI 并返回
`false`。产物移除安装包文件传输、缓存、验签、替换及重启辅助进程。默认关闭此开关。

Linux 的安装是"替换应用自己的目录再重启"：Linux 桌面应用就是一个目录（可执行文件加它旁边
的东西），安装包是那个目录的新版本（`format` 为 `zip`，内含恰好一个顶层目录）。解压发生在下载
目录里（调用系统 `unzip`），随后由一个脱离进程的辅助脚本等本进程退出，再把新目录换上去并重新启动同一个可执行文件，
失败时把旧目录放回去。因此 `SystemSupportsInstall()` 在 Linux 上为 true，安装不需要包管理器，
也不需要 root——但它要求系统已安装 `unzip` 且应用自己所在目录的父目录可写，父目录不可写时报 `permission`。

## 实现分层

- **跨平台（`src/`）**：`Updater` 的状态机与互斥（`updater.cpp`）、`UpdateSource` 注册表
  （`update_source.cpp`）、渠道/分发与商店目标校验（`store_target.*`）、版本比较（`version.*`）、
  release index 的解析与选择（`release_index_parse.*`，输入 JSON 文本，不碰网络）、Ed25519 校验与 Base64
  （`ed25519.*`）、HTTP 缝（`foundation/http.*`）。第三方代码放 `core/third_party/`：
  JSON 用 nlohmann/json，Ed25519 用 Monocypher（含 `monocypher-ed25519`）。
- **平台层**：两条核心缝均由内部自由函数或内部 `Impl` 表达。`foundation/system.h`（`system_<os>`）提供
  能力位（是否能检查/下载/安装）、默认版本号与应用名、平台/架构/系统版本、下载目录、安装以及
  `OpenExternalUrl()`；`foundation/http.h`（`http_<os>`）提供 HTTP GET（到内存或文件，支持请求头、进度与取消）。
  `Updater` 本身不携带平台缝——它是一份跨平台实现，平台差异只在这两条缝后面。

## 落地步骤与验证命令

当前状态：

1. ✅ [release-index.md](release-index.md) 定稿；版本比较、release index 解析、`channel`/`distribution` 选版、`Accept-Language` 与商店目标校验均已完成并有单元测试。
2. ✅ `Updater`、`ReleaseIndexSource` 与 `UpdaterUI` 已接入 `./codegen`，生成 C ABI 与 Rust、Dart、C#、Go、Swift 五种语言绑定；不支持的平台由跨平台默认实现兜底。
3. ✅ macOS 实现（`platform/macos/{http,system}_macos.mm`）：NSURLSession、Ed25519 校验、zip 安装与脱离式辅助进程重启、LaunchServices 打开商店。已在 macOS 主机通过单测、E2E、测试服务器与五语言绑定验证。
4. ✅ Windows 实现（`platform/windows/{http,system}_windows.cpp`）：WinHTTP、`VERSIONINFO`/`RtlGetVersion`、`ShellExecuteExW` 启动 `exe`/`msi` 外部安装器与打开商店。代码已落地，需在 Windows 主机执行构建与集成验证（尚无独立安装 E2E 脚本）。
5. ✅ Linux 实现（`platform/linux/{http,system}_linux.cpp`）：可选 `libcurl` HTTP 缝、`uname`/`/etc/os-release`、XDG 缓存目录、`zip` 目录替换与脱离式辅助脚本、`xdg-open` 打开商店。仓库已包含 `core/tests/linux_install_e2e.sh`，需在 Linux 主机执行验证。
6. ⏳ 移动端（iOS / Android / OHOS）：当前无平台文件，均走 `foundation/*_default.cpp` 默认行为；iOS 仅检查与商店跳转留待后续实现。
7. ⏳ 另起 `AppcastSource` 模块（单独的设计文档）。

可复现检查命令：

```bash
# 仓库根目录：校验生成文件、核心测试、测试服务器联测、C/C++ 示例与五语言绑定
make test

# 单独验证裁掉内置 UI 的核心构建（不链接 AppKit / WinUI 3 / GTK 4 / md4c）
cmake -S core -B core/build-no-ui -DDAZZLE_WITH_UPDATER_UI=OFF -DBUILD_TESTING=ON
cmake --build core/build-no-ui
ctest --test-dir core/build-no-ui -R dazzle_updater_tests --output-on-failure

# 按宿主系统执行端到端安装测试（脚本存在 ≠ 已在当前机器执行）
ctest --test-dir core/build -R dazzle_updater_macos_install_e2e --output-on-failure   # macOS
ctest --test-dir core/build -R dazzle_updater_linux_install_e2e --output-on-failure   # Linux
```
