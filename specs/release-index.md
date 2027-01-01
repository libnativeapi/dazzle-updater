# Release index 格式（schema 1）

Release index 是 dazzle updater 自有的数据源格式，由 `ReleaseIndexSource` 读取：一个放在任意静态
HTTP(S) 地址上的 JSON 文件，约定命名为 `releases.json`，列出应用的
各个版本和每个版本在各平台的安装包。与 Sparkle appcast 无关。

## 示例

```json
{
  "schema": 1,
  "releases": [
    {
      "version": "1.4.0",
      "displayVersion": "1.4",
      "date": "2026-09-20T08:00:00Z",
      "releaseNotes": "## 新功能\n\n- 支持暗色模式\n- 修复启动崩溃",
      "releaseNotesUrl": "https://example.com/myapp/changelog#1.4.0",
      "assets": [
        {
          "platform": "macos",
          "arch": "universal",
          "minimumSystemVersion": "12.0",
          "url": "https://example.com/myapp/MyApp-1.4.0.zip",
          "size": 48213504,
          "format": "zip",
          "signature": "E6mJ3dHn...Base64...=="
        },
        {
          "platform": "windows",
          "arch": "x64",
          "minimumSystemVersion": "10.0.17763",
          "url": "https://example.com/myapp/MyApp-1.4.0-x64.exe",
          "size": 39845888,
          "format": "exe",
          "installerArguments": "/SILENT",
          "signature": "q7PLx0bY...Base64...=="
        }
      ]
    }
  ]
}
```

## 字段

### 顶层

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `schema` | 整数 | ✅ | 格式版本，当前为 `1`。大于客户端支持的版本时查询失败（`"unsupported release index schema"`） |
| `releases` | 数组 | ✅ | 版本列表，顺序不限 |
| `channel` | 字符串 | | 顶层默认发布渠道，仅作用于未声明 `channel` 的条目；缺省为 `"stable"` |
| `distribution` | 字符串 | | 顶层默认分发平台，仅作用于未声明 `distribution`/`distributions` 的条目；缺省为 `"standalone"` |

### release

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `version` | 字符串 | ✅ | 用于比较的版本号，规则见下 |
| `displayVersion` | 字符串 | | 展示给用户的版本号，缺省用 `version` |
| `channel` | 字符串 | | 发布渠道：`stable`（缺省）、`beta`、`dev` |
| `distribution` | 字符串 | | 单个分发平台：`standalone`（缺省）、`appstore`、`msstore`、`testflight` |
| `distributions` | 数组 | | 同一版本在多个分发平台上的可用性列表（字符串或对象），存在时优先于 `distribution` |
| `platform` / `platforms` | 字符串 / 字符串数组 | | 商店分发条目的平台限制（可选，未声明时适用于当前查询平台） |
| `arch` | 字符串 | | 商店分发条目的架构限制，缺省为 `universal` |
| `minimumSystemVersion` | 字符串 | | 商店分发条目的最低系统版本限制 |
| `storeAppId` | 字符串 | | 商店应用标识（App Store 数字 ID、Microsoft Store Product ID、TestFlight 公开测试码） |
| `storeUrl` | 字符串 | | 官方商店或 TestFlight 链接（仅允许对应平台的官方域名与协议） |
| `date` | 字符串 | | 发布时间，RFC 3339；仅供展示，不参与选择 |
| `releaseNotes` | 字符串 | | 更新说明，Markdown |
| `releaseNotesUrl` | 字符串 | | 完整更新说明的网页地址 |
| `assets` | 数组 | 独立版必填 | 各平台的签名安装包；显式匹配商店分发时可为空数组 `[]` 或省略 |

`distributions` 数组的每个元素可以是分发平台名称字符串（如 `"standalone"`、`"appstore"`），也可以是对象：

```json
{
  "distribution": "appstore",
  "platform": "macos",
  "minimumSystemVersion": "13.0",
  "storeAppId": "6448123456",
  "storeUrl": "https://apps.apple.com/app/id6448123456"
}
```

对象中的 `platform`、`platforms`、`arch`、`minimumSystemVersion`、`storeAppId`、`storeUrl` 只作用于该分发平台，缺省时 `storeAppId` 与 `storeUrl` 继承所属 release 上的同名字段。

### asset

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `platform` | 字符串 | ✅ | `macos`、`windows`、`linux`、`ios`、`android`、`ohos` |
| `arch` | 字符串 | | `x64`、`arm64`、`x86`、`universal`；缺省等同 `universal` |
| `minimumSystemVersion` | 字符串 | | 本机系统版本低于它时不适用 |
| `url` | 字符串 | ✅ | 安装包下载地址 |
| `size` | 整数 | | 字节数，用于展示；下载进度以 HTTP `Content-Length` 为准 |
| `format` | 字符串 | ✅ | `zip`（macOS / Linux）、`exe`、`msi`（Windows） |
| `installerArguments` | 字符串 | | `exe`/`msi` 安装程序的命令行参数 |
| `signature` | 字符串 | ✅ | 对安装包全部字节的 Ed25519 签名，Base64 |

未知字段一律忽略，以便在不升级 `schema` 的前提下增加可选字段。必填字段缺失或类型不对的
release/asset 被跳过，不导致整个查询失败。

## 动态查询与本地化请求头

- `apple-auto` 是宿主的识别模式，索引和请求中只使用已验证的 `appstore` 或 `testflight`。此模式下 URL 预设的 `channel` 或 `distribution` 若与本次查询冲突，返回 `invalid-index`，不发送请求。
- `ReleaseIndexSource` 在请求索引地址时，若 URL 的查询串中尚未包含 `channel` 或 `distribution`，会自动补上当前查询的 `channel=<channel>&distribution=<distribution>`，使动态更新服务可以直接按参数返回对应版本，宿主无需手工拼接 URL；静态文件服务器会忽略查询参数。
- 若宿主通过 `ReleaseIndexSource::SetAcceptLanguage()` 设置了应用语言（如 `zh-Hans`、`zh-Hant`、`en-US`），索引请求会发送对应的 `Accept-Language` 请求头覆盖平台默认值，客户端直接使用服务端返回的 `releaseNotes` 和 `releaseNotesUrl`，不在 URL 上附加 `locale` 参数。该请求头只用于索引请求，安装包下载不继承。

## 选择规则

1. **渠道与分发平台取交集**：先按 `channel`（`stable` / `beta` / `dev`）与 `distribution`（`standalone` / `appstore` / `msstore` / `testflight`）精确过滤。未声明 `channel` 的旧索引条目默认属于 `stable`；未声明 `distribution` 与 `distributions` 的旧索引条目默认仅属于 `standalone`。无匹配时不跨渠道、不切换分发平台。
2. **平台兼容与资源规则**：
   - 当 `distribution` 为 `standalone` 时，必须在 `assets` 中找到适用于本机且包含有效必填字段（含 `signature`）的安装包：`platform` 等于本机平台，`arch` 等于本机架构或 `universal`（精确架构优先），`minimumSystemVersion` 不高于本机系统版本，且 `format` 属于当前平台安装器支持的格式集合（macOS / Linux 为 `zip`，Windows 为 `exe` / `msi`）。格式筛选发生在架构偏好与版本排序之前：同版本精确架构格式不支持时会回退到同版本可安装的 `universal` 包；更高版本无受支持格式时会退选较低但仍高于当前版本的可安装包。若所有满足平台、架构和系统版本条件的新版本均因格式不受支持而被排除，查询失败并返回 `unsupported-format` 及包含已排除格式与受支持格式的诊断信息。`assets` 为空或找不到兼容签名安装包时跳过该版本。
   - 当 `distribution` 为商店分发（`appstore` / `msstore` / `testflight`）时，仅当条目显式匹配该分发平台且满足其可选的 `platform`/`platforms`/`arch`/`minimumSystemVersion` 条件时才入选；允许 `assets: []` 或省略，且即使同一版本包含独立安装包也绝不提取下载地址或触发自更新，动作固定为 `open-store`。
3. 在所有适用条目中，取 `version` 严格大于当前版本的最高者（从 `beta`/`dev` 切回 `stable` 时不会降级）。
4. 没有这样的 release，即"已是最新"。

## 版本号

`version` 为点分数字，可带 SemVer 风格的预发布后缀和构建元数据：

```
1.4  1.4.0  1.4.0.2  1.5.0-beta.1  1.5.0+20260920
```

比较规则：

1. 默认忽略 `+` 之后的构建元数据。TestFlight 可显式启用下文的同版本比较。
2. 点分数字逐段按数值比较，段数不同时短的一方补 0（`1.4` == `1.4.0`）。
3. 数字部分相同时，无预发布后缀的大于有后缀的（`1.5.0` > `1.5.0-beta.1`）。
4. 预发布后缀按 SemVer 2.0 第 11 条比较（逐段：数字段按数值，其余按 ASCII，数字段小于非数字段）。

不符合此语法的 `version`（包括当前版本）视为无效：无效的 release 被跳过；当前版本无效时
查询失败。

### TestFlight 构建号

宿主调用 `SetTestFlightBuildComparisonEnabled(true)` 且分发为 `testflight` 时，
将当前版本设为 `1.0.0+25`，索引可返回
`{"version":"1.0.0+26","distribution":"testflight","assets":[]}`。
手动和后台检查都先按上述版本规则比较，只有相等时才比较构建号。
每段为无符号 64 位十进制整数，按段比较，缺段补零，例如 `1.9 < 1.10 = 1.10.0`。
任一侧缺少构建号、含非数字段、空段或溢出时，不提示同版本更新。
营销版本更高时仍可入选，同一新版本优先选有可比构建号的最高构建。
完整 `version` 用于跳过版本。自定义 `displayVersion` 未含 `+` 时会补上数字构建后缀。

## 签名

- 算法 Ed25519，对安装包文件的全部字节签名，签名与公钥均为 Base64。
- 公钥由应用通过 `Updater::SetPublicKey()` 内置，不出现在 release index 里。
- release index 本身不签名：篡改 release index 最多指向另一个同样需要有效签名的安装包，且版本必须高于当前版本，
  不能回退。release index 的签名留待以后（届时通过新增可选字段加入）。
- 签名与发布工具：dazzle updater 提供跨平台 CLI `dazzle-updater`（`core/tools/cli/`，见 [CLI 文档](../core/tools/cli/README.md)），
  支持密钥生成（`keygen`）、公钥导出（`pubkey`）、签包与验签（`sign` / `verify`）、并行构建产物合并（`index init/add/merge`）
  与复用真实客户端选择器的发布预检（`index validate` / `preflight`）。任何能输出 Ed25519 原始签名的工具也同样兼容
  （Sparkle 的 `generate_keys` / `sign_update` 产出的密钥与签名同样有效）。
