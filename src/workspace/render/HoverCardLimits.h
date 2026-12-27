#pragma once

#include <string_view>
#include <cstddef>

#include "workspace/UiMetrics.h"

namespace microide::workspace {

inline constexpr std::size_t kEditorHoverPopupMaxPluginTitleLines = 2;
inline constexpr std::size_t kEditorHoverPopupMaxPluginContentLines = 12;
inline constexpr std::size_t kEditorHoverPopupMaxHeaderLines = 3;
inline constexpr float kEditorHoverPopupPadding = ui::kGapL;
inline constexpr float kEditorHoverPopupLineGap = ui::kGapXs;
inline constexpr float kEditorHoverPopupSectionGap = ui::kGapM;
inline constexpr float kEditorHoverPopupGap = ui::kGapM;
inline constexpr std::size_t kEditorHoverPopupMaxSummaryLines = 4;
inline constexpr std::size_t kEditorHoverPopupMaxDiagnosticLines = 10;
inline constexpr std::size_t kMaxHoverTextBytes = 8192;
inline constexpr std::string_view kQuickFixShortcutHint = "Ctrl+.";

}
