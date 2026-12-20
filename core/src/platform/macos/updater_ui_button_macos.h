#pragma once

#import <AppKit/AppKit.h>

namespace dazzle_updater::internal {

// Keep the native demo and the update windows on the same AppKit style and size.
inline void StyleActionButton(NSButton* view, bool primary) {
  view.bezelStyle = NSBezelStyleRounded;
  if (@available(macOS 26.0, *)) {
#if defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
    view.bezelStyle = NSBezelStyleGlass;
    view.tintProminence = primary ? NSTintProminencePrimary : NSTintProminenceNone;
#endif
    view.controlSize = NSControlSizeLarge;
  }
}

}  // namespace dazzle_updater::internal
