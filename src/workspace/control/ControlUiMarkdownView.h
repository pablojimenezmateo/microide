#pragma once

#include <cstddef>

#include "workspace/control/ControlUiQuery.h"
#include "workspace/render/PreparedFrameState.h"

namespace microide::workspace {

void AddMarkdownViewControlUiElements(ControlUiElements& out, std::size_t group,
                                      const PreparedFrameState::MarkdownViewPaint& view);

}
