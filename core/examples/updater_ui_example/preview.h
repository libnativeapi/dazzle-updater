#pragma once

#include "../../src/updater_ui_runner.h"

#include <vector>

namespace dazzle_updater::demo {

// Adjacent entries with the same nonempty group form a submenu on all three hosts.
struct PreviewItem {
  const char* group;
  const char* title;
  internal::UiState state;
  const char* variant = "";
  internal::UiErrorStep error_step = internal::UiErrorStep::kCheck;
};

const char* PreviewTitle();
const char* PreviewHint();
const std::vector<PreviewItem>& PreviewItems();
bool ShowPreview(int index, internal::UiRunner& runner = internal::GetUiRunner());

}  // namespace dazzle_updater::demo
