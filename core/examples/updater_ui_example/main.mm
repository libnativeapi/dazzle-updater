// A host application for the built-in update windows: a small window of its own, a
// "Check for Updates…" menu item, and UpdaterUI's windows on top of it. It is the
// example for ../../../specs/updater-ui.md — the whole update flow in one line per entry
// point, with no UI of its own to write.
//
// Usage:
//   updater_ui_example [--dark | --light] [<release-index-url> [<public-key>
//                       [<current-version>]]]
//
// `--dark` and `--light` pin the appearance, so both can be looked at without changing
// the system's own; without either, the windows follow the system.
//
// Without arguments the three come from this bundle's Info.plist (DazzleUpdaterDemoFeedURL,
// DazzleUpdaterDemoPublicKey and CFBundleShortVersionString), which is what demo.sh writes: the
// feed survives the update, because the package the installer puts in place is a copy of
// this bundle with a higher version.
//
// Running it inside a bundle matters: macOS gives a window to a bundled application, and
// UpdaterUI asks the platform for the application's own icon and name.

#import <AppKit/AppKit.h>

#include <dazzle_updater.h>

#include "preview.h"
#include "../../src/platform/macos/updater_ui_button_macos.h"

#include <cstdio>
#include <string>
#include <vector>

namespace demo = dazzle_updater::demo;

namespace {

std::string ToUtf8(NSString* value) {
  if (value == nil) {
    return "";
  }
  const char* utf8 = [value UTF8String];
  return utf8 != nullptr ? std::string(utf8) : std::string();
}

/// A string from this bundle's Info.plist, or "" when it is not there.
std::string InfoString(NSString* key) {
  return ToUtf8([[NSBundle mainBundle] objectForInfoDictionaryKey:key]);
}

void PrintConfiguration(const std::string& feed, const std::string& key,
                        const std::string& version) {
  std::printf("feed:            %s\n", feed.empty() ? "(none)" : feed.c_str());
  std::printf("public key:      %s\n", key.empty() ? "(none)" : key.c_str());
  std::printf("current version: %s\n", version.c_str());
  std::fflush(stdout);
}

}  // namespace

@interface DazzleUpdaterDemoHost : NSObject <NSApplicationDelegate>
@end

@implementation DazzleUpdaterDemoHost {
  NSWindow* _window;
  NSTextField* _title;
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
  // The icon straight from this bundle: macOS caches application icons by bundle
  // identifier, and the demo is rebuilt under the same identifier again and again, so a
  // changed icon would otherwise keep showing its predecessor.
  NSString* icns = [[NSBundle mainBundle] pathForResource:@"DazzleUpdaterDemo" ofType:@"icns"];
  NSImage* icon = icns != nil ? [[NSImage alloc] initWithContentsOfFile:icns] : nil;
  if (icon != nil) {
    [NSApp setApplicationIconImage:icon];
  }
  [self buildMenu];
  [self buildWindow];
  [NSApp activateIgnoringOtherApps:YES];

  // Without a feed, leave the host ready for offline previews.
  if (!dazzle_updater::ReleaseIndexSource::GetInstance().GetUrl().empty()) {
    dazzle_updater::UpdaterUI::GetInstance().CheckForUpdates();
  }
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
  return YES;
}

- (void)checkForUpdates:(id)sender {
  dazzle_updater::UpdaterUI::GetInstance().CheckForUpdates();
}

/// Back to the first run: the answers UpdaterUI stored (the automatic-checks question, the
/// skipped version) are forgotten, and the version this copy reports goes back to the one
/// the demo started with — so the next check finds the 2.0.0 release again, whether or not
/// it was installed in between.
- (void)resetDemoState:(id)sender {
  dazzle_updater::UpdaterUI::GetInstance().ResetPreferences();
  const std::string reset = InfoString(@"DazzleUpdaterDemoResetVersion");
  if (!reset.empty()) {
    dazzle_updater::Updater::GetInstance().SetCurrentVersion(reset);
  }
  [self refreshTitle];
}

- (void)refreshTitle {
  const std::string name = InfoString(@"CFBundleName");
  const std::string version = dazzle_updater::Updater::GetInstance().GetCurrentVersion();
  _title.stringValue = [NSString stringWithFormat:@"%s %s",
                                                  name.empty() ? "DazzleUpdater" : name.c_str(),
                                                  version.c_str()];
}

- (void)checkInBackground:(id)sender {
  // The silent entry point: nothing is shown unless there is something to tell the user
  // about, and the question about automatic checks is asked the first time.
  dazzle_updater::UpdaterUI::GetInstance().CheckForUpdatesInBackground();
}

- (void)preview:(NSMenuItem*)sender {
  if (!demo::ShowPreview(static_cast<int>(sender.tag))) {
    NSBeep();
  }
}

- (NSMenu*)previewMenu {
  NSMenu* menu = [[NSMenu alloc] initWithTitle:@(demo::PreviewTitle())];
  NSMenu* target = menu;
  int index = 0;
  for (const auto& entry : demo::PreviewItems()) {
    NSString* group = @(entry.group);
    if (!group.length) {
      target = menu;
    } else if (![target.title isEqualToString:group]) {
      target = [[NSMenu alloc] initWithTitle:group];
      [menu addItemWithTitle:group action:nil keyEquivalent:@""].submenu = target;
    }
    NSMenuItem* item = [target addItemWithTitle:@(entry.title)
                                         action:@selector(preview:)
                                  keyEquivalent:@""];
    item.target = self;
    item.tag = index++;
  }
  return menu;
}

- (void)buildMenu {
  NSMenu* menu_bar = [[NSMenu alloc] init];
  NSMenuItem* application_item = [[NSMenuItem alloc] init];
  [menu_bar addItem:application_item];
  NSMenu* application_menu = [[NSMenu alloc] init];
  [application_menu addItemWithTitle:@"Check for Updates…"
                              action:@selector(checkForUpdates:)
                       keyEquivalent:@"u"];
  [application_menu addItemWithTitle:@"Check in Background"
                              action:@selector(checkInBackground:)
                       keyEquivalent:@""];
  [application_menu addItem:[NSMenuItem separatorItem]];
  [application_menu addItemWithTitle:@"Reset Demo State"
                              action:@selector(resetDemoState:)
                       keyEquivalent:@"r"];
  [application_menu addItem:[NSMenuItem separatorItem]];
  NSString* quit = [NSString stringWithFormat:@"Quit %@",
                                              [[NSProcessInfo processInfo] processName]];
  [application_menu addItemWithTitle:quit action:@selector(terminate:) keyEquivalent:@"q"];
  application_item.submenu = application_menu;
  [menu_bar addItemWithTitle:@(demo::PreviewTitle()) action:nil keyEquivalent:@""].submenu =
      [self previewMenu];
  [NSApp setMainMenu:menu_bar];
}

- (void)buildWindow {
  const std::string name = InfoString(@"CFBundleName");

  NSButton* reset = [NSButton buttonWithTitle:@"Reset Demo"
                                      target:self
                                      action:@selector(resetDemoState:)];
  NSButton* background = [NSButton buttonWithTitle:@"Check in Background"
                                           target:self
                                           action:@selector(checkInBackground:)];
  NSButton* check = [NSButton buttonWithTitle:@"Check for Updates…"
                                      target:self
                                      action:@selector(checkForUpdates:)];
  check.keyEquivalent = @"\r";
  NSPopUpButton* preview = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:YES];
  NSMenu* menu = [self previewMenu];
  [menu insertItemWithTitle:menu.title action:nil keyEquivalent:@"" atIndex:0];
  preview.menu = menu;

  for (NSButton* button in @[ reset, background, check, preview ]) {
    dazzle_updater::internal::StyleActionButton(button, button == check);
    [button sizeToFit];
  }

  // Measure the native controls after styling so the larger titles never clip.
  NSStackView* actions = [NSStackView stackViewWithViews:@[ reset, background, check ]];
  actions.orientation = NSUserInterfaceLayoutOrientationHorizontal;
  actions.spacing = 12;
  const NSSize row = actions.fittingSize;
  const CGFloat width = MAX(520, 40 + row.width);
  NSView* content = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, width, 150)];
  actions.frame = NSMakeRect(width - 20 - row.width, 20, row.width, row.height);
  [content addSubview:actions];

  NSImage* icon = [NSApp applicationIconImage];
  NSImageView* icon_view = [[NSImageView alloc] initWithFrame:NSMakeRect(20, 64, 64, 64)];
  icon_view.image = icon != nil ? icon : [NSImage imageNamed:NSImageNameApplicationIcon];
  [content addSubview:icon_view];

  const CGFloat preview_width = MAX(134, NSWidth(preview.frame));
  preview.frame = NSMakeRect(width - 20 - preview_width, 106 - NSHeight(preview.frame) / 2,
                             preview_width, NSHeight(preview.frame));
  [content addSubview:preview];

  _title = [NSTextField labelWithString:@""];
  _title.font = [NSFont boldSystemFontOfSize:15];
  _title.frame = NSMakeRect(100, 96, NSMinX(preview.frame) - 112, 20);
  [self refreshTitle];
  [content addSubview:_title];

  NSTextField* detail = [NSTextField labelWithString:@(demo::PreviewHint())];
  detail.textColor = [NSColor secondaryLabelColor];
  detail.font = [NSFont systemFontOfSize:11];
  detail.frame = NSMakeRect(100, 68, width - 120, 18);
  [content addSubview:detail];

  _window = [[NSWindow alloc] initWithContentRect:content.bounds
                                        styleMask:NSWindowStyleMaskTitled |
                                                  NSWindowStyleMaskClosable |
                                                  NSWindowStyleMaskMiniaturizable
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
  _window.title = [NSString stringWithFormat:@"%s", name.empty() ? "DazzleUpdater" : name.c_str()];
  _window.contentView = content;
  _window.releasedWhenClosed = NO;
  [_window center];
  [_window makeKeyAndOrderFront:nil];
}

@end

int main(int argc, char** argv) {
  @autoreleasepool {
    dazzle_updater::Updater& updater = dazzle_updater::Updater::GetInstance();
    dazzle_updater::UpdaterUI& ui = dazzle_updater::UpdaterUI::GetInstance();

    // The arguments win over the bundle's Info.plist, so the same binary can be pointed
    // at another feed from a terminal.
    std::vector<std::string> arguments(argv + 1, argv + argc);
    NSString* appearance = nil;
    for (auto it = arguments.begin(); it != arguments.end();) {
      if (*it == "--dark") {
        appearance = NSAppearanceNameDarkAqua;
        it = arguments.erase(it);
      } else if (*it == "--light") {
        appearance = NSAppearanceNameAqua;
        it = arguments.erase(it);
      } else {
        ++it;
      }
    }
    const std::string feed = !arguments.empty() ? arguments[0] : InfoString(@"DazzleUpdaterDemoFeedURL");
    const std::string key =
        arguments.size() > 1 ? arguments[1] : InfoString(@"DazzleUpdaterDemoPublicKey");
    const std::string version =
        arguments.size() > 2 ? arguments[2] : InfoString(@"CFBundleShortVersionString");
    PrintConfiguration(feed, key, version);

    if (feed.empty() && key.empty()) {
      std::puts("No feed configured. Select a window from UI Preview.");
    } else if (feed.empty() || key.empty()) {
      std::fprintf(stderr,
                   "no release index or public key: pass them as arguments, or run "
                   "demo.sh, which writes them into this bundle's Info.plist\n");
    } else {
      dazzle_updater::ReleaseIndexSource::GetInstance().SetUrl(feed);
      updater.SetPublicKey(key);
      // Needed only when the platform cannot tell the version by itself — that is, when
      // the binary runs outside its bundle.
      if (!version.empty()) {
        updater.SetCurrentVersion(version);
      }
      // Automatic downloads off, so the demo shows the Available window before anything
      // is fetched; the check box in the window can turn them on.
      ui.SetAutomaticDownloadsEnabled(false);
    }

    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    if (appearance != nil) {
      [NSApp setAppearance:[NSAppearance appearanceNamed:appearance]];
    }
    DazzleUpdaterDemoHost* host = [[DazzleUpdaterDemoHost alloc] init];
    [NSApp setDelegate:host];
    [NSApp run];
  }
  return 0;
}
