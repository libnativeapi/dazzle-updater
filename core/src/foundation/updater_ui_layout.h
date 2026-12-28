#pragma once

// Desktop content coordinates, below the title bar. Only the first line is
// anchored to the icon. Additional lines expand the header downwards.
namespace dazzle_updater::internal::ui_layout {

constexpr int kMargin = 20;  // sides and bottom
constexpr int kTopPadding = 8;  // below a blended/transparent title bar (macOS, Windows)
constexpr int kHeaderBarTopPadding = kMargin;  // below a separated GTK header bar
constexpr int kUndecoratedTopPadding = 12;
// Visible icon bounds. Native icon canvases can include transparent padding.
constexpr int kIconSize = 52;
constexpr int kIconGap = 12;
// Balance a two-line header beside the icon without moving its first line on wrap.
constexpr int kHeadingOffset = 8;
constexpr int kButtonMinWidth = 72;
constexpr int kTextGap = 8;
constexpr int kGroupGap = 12;

}  // namespace dazzle_updater::internal::ui_layout
