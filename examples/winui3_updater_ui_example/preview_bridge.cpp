#include "../../core/examples/updater_ui_example/preview.h"

namespace demo = dazzle_updater::demo;

// The text is borrowed from the example's static menu, never allocated by the caller.
extern "C" __declspec(dllexport) const char* dazzle_demo_preview_text(int index, int group) {
  try {
    if (index == -1) {
      return group ? demo::PreviewHint() : demo::PreviewTitle();
    }
    const auto& items = demo::PreviewItems();
    if (index >= 0 && index < static_cast<int>(items.size())) {
      return group ? items[index].group : items[index].title;
    }
  } catch (...) {
  }
  return nullptr;
}

extern "C" __declspec(dllexport) int dazzle_demo_preview_show(int index) {
  try {
    return demo::ShowPreview(index);
  } catch (...) {
    return 0;
  }
}
