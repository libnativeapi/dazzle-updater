#pragma once

#include <cstdint>
#include <string>

namespace dazzle_updater {

/**
 * @brief The built-in update windows.
 *
 * Updater draws no UI, and an application that has its own interface can use Updater
 * directly. UpdaterUI is the optional module for applications that would rather not: it
 * walks the user through checking, reading the release notes, downloading and installing
 * (or opening the app store) with the platform's own windows (AppKit on macOS, WinUI 3
 * on Windows, GTK 4 on Linux).
 *
 * It is only a user of Updater: every release it shows and every action it takes comes
 * from Updater, and it adds no update logic of its own. Configure Updater's source and
 * public key as usual, then change the two entry points. The two can be mixed in one
 * application, but not at the same time: while UpdaterUI is running, calling Updater's
 * actions directly answers `"another operation is in progress"`, and the other way
 * round.
 *
 * Calls return immediately. Updater's blocking actions run on this module's worker
 * thread; window work is dispatched internally to the platform's UI thread. On Windows
 * the first check must run on the WinUI 3 host's XAML thread; later calls may come from
 * any thread. Linux requires an initialized GTK 4 host and its main loop. This is the
 * only module in dazzle_updater that owns a thread.
 *
 * What the user answers is remembered by the preferences seam: `NSUserDefaults` on macOS,
 * `HKCU\Software\{Company}\{App}\dazzle_updater` (or `HKCU\Software\{App}\dazzle_updater`
 * without `CompanyName`) on Windows, and `$XDG_CONFIG_HOME/dazzle/<app>.conf` on Linux;
 * iOS, Android, OHOS, and any build with `-DDAZZLE_WITH_UPDATER_UI=OFF` use the
 * cross-platform in-memory default (answers last for the current process only). Updater
 * itself persists nothing.
 *
 * Typical usage:
 * @code
 * dazzle_updater::ReleaseIndexSource::GetInstance().SetUrl("https://example.com/myapp/releases.json");
 * dazzle_updater::Updater::GetInstance().SetPublicKey("pfIShU4dEXqPd5ObYNfDBiQWcXozk7estwzTnF9BamQ=");
 *
 * // After the application has started:
 * dazzle_updater::UpdaterUI::GetInstance().CheckForUpdatesInBackground();
 *
 * // The "Check for Updates…" menu item:
 * dazzle_updater::UpdaterUI::GetInstance().CheckForUpdates();
 * @endcode
 *
 * Building without the module: configure with `-DDAZZLE_WITH_UPDATER_UI=OFF`. The
 * platform window backends, platform preference stores, the Markdown renderer (and md4c),
 * and the system UI frameworks are then left out of the library; the cross-platform state
 * machine, wording table, C ABI and fallback seams stay compiled so the entry points
 * answer false and preferences remain in memory, exactly as on a platform without built-in
 * windows. No source file changes, and the C ABI stays the same, so an application or
 * binding built either way links and runs.
 */
class UpdaterUI {
 public:
  /**
   * @brief Get the singleton instance of UpdaterUI.
   *
   * @return Reference to the singleton UpdaterUI instance
   */
  static UpdaterUI& GetInstance();

  /**
   * @brief Check for updates because the user asked, and show the whole flow.
   *
   * The window opens at once in the Checking state. An update, "you are up to date" and
   * an error are all reported in it, and the user can go on to download and install.
   * When a window of this module is already up, it is brought to the front instead of
   * starting a second round, and a check already running is adopted rather than
   * repeated: Updater's check cannot be interrupted, so cancelling only closes the
   * window and drops the answer.
   *
   * A version the user skipped is shown as usual: skipping applies to the silent checks
   * below.
   *
   * @return true when a round was started or brought forward; false when this platform
   *   has no built-in windows, or when the module was left out of the build
   *   (`DAZZLE_WITH_UPDATER_UI=OFF`), in which case nothing is shown and nothing is
   *   checked.
   *
   * @note Platform availability:
   * macOS: ✅ (AppKit; returns false when built with `DAZZLE_WITH_UPDATER_UI=OFF`)
   * Windows: ⚠️ (WinUI 3 host; requires Windows App SDK 1.8 + cppwinrt at build time and first check on the host XAML UI thread)
   * Linux: ⚠️ (GTK 4 host; requires `gtk4` via pkg-config at build time and an initialized GTK main loop at runtime)
   * iOS: ❌ (not implemented; returns false)
   * Android: ❌ (not implemented; returns false)
   * OHOS: ❌ (not implemented; returns false)
   */
  bool CheckForUpdates();

  /**
   * @brief Check for updates silently, and show a window only when there is something to
   *   tell the user about.
   *
   * Meant for application start-up and for the application's own timer. Nothing is shown
   * when the check finds no update, fails, or finds the version the user skipped; and
   * nothing is shown when the user has turned automatic checks off. When an update is
   * found and automatic downloads are on, the download runs in the background and the
   * user's first window is the one offering to install it.
   *
   * While the user has never answered whether to check automatically, this asks first,
   * in a window of its own, and carries on with the check when the answer is yes. An
   * application that called SetAutomaticChecksEnabled() itself is never asked.
   *
   * When a window of this module is already up, or an update is already downloaded and
   * waiting, this does nothing.
   *
   * @return true when the call was handled; false when this platform has no built-in
   *   windows, or when the module was left out of the build
   *   (`DAZZLE_WITH_UPDATER_UI=OFF`).
   *
   * @note Platform availability:
   * macOS: ✅ (AppKit; returns false when built with `DAZZLE_WITH_UPDATER_UI=OFF`)
   * Windows: ⚠️ (WinUI 3 host; requires Windows App SDK 1.8 + cppwinrt at build time and first check on the host XAML UI thread)
   * Linux: ⚠️ (GTK 4 host; requires `gtk4` via pkg-config at build time and an initialized GTK main loop at runtime)
   * iOS: ❌ (not implemented; returns false)
   * Android: ❌ (not implemented; returns false)
   * OHOS: ❌ (not implemented; returns false)
   */
  bool CheckForUpdatesInBackground();

  /**
   * @brief Check for updates silently only when a scheduled check is due.
   *
   * Meant for host timers, application launch, and system wake handlers. Returns false
   * when this platform has no built-in windows or when the module was left out of the
   * build (`DAZZLE_WITH_UPDATER_UI=OFF`). Otherwise:
   * - While the user has not answered the automatic-checks question yet, shows the
   *   one-time permission prompt and runs the check if the user accepts.
   * - When automatic checks are disabled, a window is visible, an update is already
   *   downloaded and waiting, a check or download is already in flight, or the next
   *   scheduled check is not yet due (interval, failure backoff, or remind-later snooze),
   *   this does nothing and sends no background request.
   * - When due, starts a silent background check.
   *
   * @return true when the call was handled; false when this platform has no built-in
   *   windows, or when the module was left out of the build
   *   (`DAZZLE_WITH_UPDATER_UI=OFF`).
   *
   * @note Platform availability:
   * macOS: ✅ (AppKit; returns false when built with `DAZZLE_WITH_UPDATER_UI=OFF`)
   * Windows: ⚠️ (WinUI 3 host; requires Windows App SDK 1.8 + cppwinrt at build time and first check on the host XAML UI thread)
   * Linux: ⚠️ (GTK 4 host; requires `gtk4` via pkg-config at build time and an initialized GTK main loop at runtime)
   * iOS: ❌ (not implemented; returns false)
   * Android: ❌ (not implemented; returns false)
   * OHOS: ❌ (not implemented; returns false)
   */
  bool CheckForUpdatesIfDue();

  /**
   * @brief Whether a scheduled automatic update check is due right now.
   *
   * True when GetNextUpdateCheckDelaySeconds() is 0 (the platform has built-in UI,
   * automatic checks are not disabled, no window or operation is active, and the check
   * interval, failure backoff and remind-later snooze have all elapsed — or the one-time
   * permission question has not been answered yet).
   *
   * @return true when calling CheckForUpdatesIfDue() would prompt or start a check.
   */
  bool IsUpdateCheckDue() const;

  /**
   * @brief Seconds remaining until the next scheduled automatic check is due.
   *
   * Hosts can use this to arm their own timer or wake handler:
   * - `-1`: automatic checks are disabled or this platform/build has no built-in UI.
   * - `0`: a scheduled check (or first-run permission prompt) is due now.
   * - `> 0`: wait this many seconds before calling CheckForUpdatesIfDue().
   *
   * Accounts for the configured check interval, exponential failure backoff with bounded
   * jitter, remind-later snooze, sleep/resume forward jumps, and backwards clock rollback.
   *
   * @return Delay in seconds (`>= 0`), or `-1` when automatic checks will not run.
   */
  int64_t GetNextUpdateCheckDelaySeconds() const;

  /**
   * @brief Unix epoch timestamp (in seconds) of the last successful update check.
   *
   * Updated by both manual and background checks when the check itself succeeds.
   *
   * @return Epoch seconds of the last successful check, or `0` if never checked.
   */
  int64_t GetLastUpdateCheckTime() const;

  /**
   * @brief Configure the interval between scheduled automatic update checks.
   *
   * Persisted alongside the user's other UpdaterUI preferences.
   * - Default: `86400` seconds (24 hours).
   * - `0`: restores the default (`86400` seconds).
   * - `< 0`: invalid, ignored (leaves the current interval unchanged).
   * - Positive values are clamped to `[3600, 31536000]` seconds (1 hour to 365 days).
   *
   * @param seconds Interval in seconds, or `0` to restore the default.
   */
  void SetUpdateCheckInterval(int64_t seconds);

  /**
   * @brief Get the effective interval between scheduled automatic update checks.
   *
   * @return Effective interval in seconds (default `86400`).
   */
  int64_t GetUpdateCheckInterval() const;

  /**
   * @brief Snooze ("remind later") automatic update prompts for a duration.
   *
   * Persisted alongside the user's other UpdaterUI preferences. Clicking "Later" (or
   * closing) on the Available, Downloaded, or Ready window sets this automatically for the
   * current check interval. Snooze is cleared when it expires, when a newer version is
   * found, when the user skips the version, when the user starts a manual
   * CheckForUpdates(), or on ResetPreferences().
   *
   * - `0`: clears any active snooze immediately.
   * - `< 0`: invalid, ignored.
   * - Positive values are clamped to `[1, 2592000]` seconds (up to 30 days).
   *
   * @param seconds Snooze duration in seconds from now, or `0` to clear.
   */
  void SnoozeUpdateReminder(int64_t seconds);

  /**
   * @brief Unix epoch timestamp (in seconds) until which update reminders are snoozed.
   *
   * @return Epoch seconds when the active snooze expires, or `0` when not snoozed.
   */
  int64_t GetSnoozeUntil() const;

  /**
   * @brief Whether one of the update windows is on screen.
   *
   * An application can use this to disable its "Check for Updates…" menu item while a
   * round is running.
   *
   * @return true while a window of this module is showing.
   */
  bool IsVisible() const;

  /**
   * @brief Set the application name the windows use in their wording.
   *
   * The default comes from the platform: the main bundle's `CFBundleName` on macOS, the
   * main executable's `ProductName` VERSIONINFO on Windows.
   *
   * @param name The name to show; "" restores the platform's own.
   */
  void SetAppName(const std::string& name);

  /**
   * @brief Get the application name the windows use in their wording.
   *
   * @return The name set with SetAppName(), or the platform's own when none was set.
   */
  std::string GetAppName() const;

  /**
   * @brief Set the accent colour of the built-in update windows.
   *
   * Changes apply to open windows on the UI thread and to future windows.
   * This setting is local to the process and leaves the host theme alone.
   * Use an sRGB colour in `#RRGGBB` format or an empty string to restore the platform
   * default. Invalid colours leave the previous setting unchanged.
   *
   * @param color The accent colour to use.
   *
   * @note Platform availability:
   * macOS: ✅ (default buttons, check boxes, links and progress bars)
   * Windows: ✅ (WinUI 3 buttons, check boxes, links and progress bars outside high contrast)
   * Linux: ✅ (GTK 4 buttons, check boxes, links and progress bars)
   * iOS: ❌ (no built-in windows)
   * Android: ❌ (no built-in windows)
   * OHOS: ❌ (no built-in windows)
   */
  void SetAccentColor(const std::string& color);

  /**
   * @brief Get the configured accent colour.
   *
   * @return The `#RRGGBB` value set with SetAccentColor(), or "" for the platform default.
   */
  std::string GetAccentColor() const;

  /**
   * @brief Set the colour scheme (appearance) of the built-in update windows.
   *
   * Changes apply to open windows on the UI thread and to future windows.
   * This setting is local to the process and leaves the host theme alone.
   * Accepted values are `"light"`, `"dark"`, and `"system"` (or `""` to restore
   * `"system"`). Invalid values leave the previous setting unchanged.
   *
   * @param appearance `"light"`, `"dark"`, `"system"`, or `""` for `"system"`.
   *
   * @note Platform availability:
   * macOS: ✅ (explicit AppKit light/dark NSAppearance, preserving high contrast; `"system"` inherits NSApp/system)
   * Windows: ✅ (WinUI 3 ElementTheme, page/card brushes, caption buttons and DWM frame outside high contrast)
   * Linux: ✅ (GTK 4 / Omarchy light/dark window stylesheet when overriding host appearance)
   * iOS: ❌ (no built-in windows)
   * Android: ❌ (no built-in windows)
   * OHOS: ❌ (no built-in windows)
   */
  void SetAppearance(const std::string& appearance);

  /**
   * @brief Get the configured appearance.
   *
   * @return `"light"`, `"dark"`, or `"system"` (default).
   */
  std::string GetAppearance() const;

  /**
   * @brief Set the background colour of the built-in update windows.
   *
   * Changes apply to open windows on the UI thread and to future windows.
   * This setting is local to the process and leaves the host theme alone.
   * Use an sRGB colour in `#RRGGBB` format or an empty string to restore the platform
   * default. Invalid colours leave the previous setting unchanged.
   *
   * When appearance is `"system"`, controls and text adapt their light/dark polarity to
   * the configured background colour so they remain legible; an explicit `"light"` or
   * `"dark"` set with SetAppearance() takes precedence for control contrast.
   *
   * @param color The background colour to use.
   *
   * @note Platform availability:
   * macOS: ✅ (AppKit window background, release-notes surface, and matching light/dark appearance when appearance is `"system"`)
   * Windows: ✅ (WinUI 3 page and release-notes card backgrounds, caption buttons and DWM frame outside high contrast)
   * Linux: ✅ (GTK 4 / Omarchy window, header bar, and release-notes surface stylesheet)
   * iOS: ❌ (no built-in windows)
   * Android: ❌ (no built-in windows)
   * OHOS: ❌ (no built-in windows)
   */
  void SetBackgroundColor(const std::string& color);

  /**
   * @brief Get the configured background colour.
   *
   * @return The `#RRGGBB` value set with SetBackgroundColor(), or "" for the platform default.
   */
  std::string GetBackgroundColor() const;

  /**
   * @brief Whether updates may be checked for automatically.
   *
   * False both while the user has not answered the question yet and when the user said
   * no; CheckForUpdatesInBackground() does nothing either way. The answer the user gives
   * in the permission window and the value an application sets in its own settings go to
   * the same place, and calling this once is an answer: the user is not asked again.
   *
   * @param enabled Whether silent checks may run.
   */
  void SetAutomaticChecksEnabled(bool enabled);

  /**
   * @brief Whether the user agreed to automatic update checks.
   *
   * @return true when the user (or the application) said yes.
   */
  bool IsAutomaticChecksEnabled() const;

  /**
   * @brief Whether an update found by a silent check is downloaded before the user is
   *   told about it.
   *
   * With this on, the first window the user sees offers to install an already downloaded
   * update. Off by default.
   *
   * @param enabled Whether to download in the background.
   */
  void SetAutomaticDownloadsEnabled(bool enabled);

  /**
   * @brief Whether silent downloads are on.
   *
   * Always false while SetAutomaticDownloadsAllowed(false) is in effect, whatever
   * SetAutomaticDownloadsEnabled() was last given.
   *
   * @return true when silent checks download the update they find.
   */
  bool IsAutomaticDownloadsEnabled() const;

  /**
   * @brief Whether the application allows automatic downloads at all.
   *
   * False removes the automatic-downloads check box from every window, so the choice is
   * the application's alone. True by default.
   *
   * @param allowed Whether the windows may offer automatic downloads.
   */
  void SetAutomaticDownloadsAllowed(bool allowed);

  /**
   * @brief Whether the application allows automatic downloads.
   *
   * @return The value set with SetAutomaticDownloadsAllowed(), true if never set.
   */
  bool IsAutomaticDownloadsAllowed() const;

  /**
   * @brief Forget what the user answered and all persisted scheduling state: the
   *   automatic-checks question, the automatic-downloads choice, the skipped version,
   *   check interval, last check time, failure backoff, and remind-later snooze.
   *
   * Afterwards the module behaves as on a first run: the next
   * CheckForUpdatesInBackground() or CheckForUpdatesIfDue() asks the permission question
   * again, and a version the user skipped or snoozed is offered again. Meant for an
   * application's own "reset" path, and for demos and tests that want to walk the flow
   * more than once.
   *
   * @note Platform availability:
   * macOS: ✅ (clears the keys in `NSUserDefaults`; in-memory only when `DAZZLE_WITH_UPDATER_UI=OFF`)
   * Windows: ✅ (clears the values in `HKCU\Software\{Company}\{App}\dazzle_updater`; in-memory only when `DAZZLE_WITH_UPDATER_UI=OFF`)
   * Linux: ✅ (rewrites `$XDG_CONFIG_HOME/dazzle/<app>.conf`; in-memory only when `DAZZLE_WITH_UPDATER_UI=OFF`)
   * iOS: ⚠️ (clears in-memory answers of this process)
   * Android: ⚠️ (clears in-memory answers of this process)
   * OHOS: ⚠️ (clears in-memory answers of this process)
   */
  void ResetPreferences();

 private:
  UpdaterUI();
  ~UpdaterUI();
  UpdaterUI(const UpdaterUI&) = delete;
  UpdaterUI& operator=(const UpdaterUI&) = delete;
  UpdaterUI(UpdaterUI&&) = delete;
  UpdaterUI& operator=(UpdaterUI&&) = delete;
};

}  // namespace dazzle_updater
