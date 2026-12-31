#include "workspace/control/ControlUiMarkdownView.h"

#include <string>
#include <string_view>

namespace microide::workspace {

namespace {

ControlUiElement* AddVisiblePart(ControlUiElements& out, std::string_view kind, std::string_view name, const SDL_FRect& rect,
                                 const SDL_FRect& pane, std::string_view label) {
  SDL_FRect visible{};
  if (!SDL_GetRectIntersectionFloat(&rect, &pane, &visible)) {
    return nullptr;
  }
  AddControlUiElement(out, kind, name, visible, std::string(label));
  return &out.back();
}

}

void AddMarkdownViewControlUiElements(ControlUiElements& out, std::size_t group,
                                      const PreparedFrameState::MarkdownViewPaint& view) {
  if (!view.shown || view.layout == nullptr) {
    return;
  }
  const MarkdownLayout& layout = *view.layout;
  const std::string prefix = "markdown/" + std::to_string(group) + "/";
  for (std::size_t r = view.first_row; r < view.end_row && r < layout.rows.size(); ++r) {
    const MarkdownRow& row = layout.rows[r];
    const float top = view.content.y + row.y - view.scroll;
    std::string text(layout.MarkerText(row));
    for (std::uint32_t s = 0; s < row.span_count; ++s) {
      const MarkdownSpan& span = layout.spans[row.first_span + s];
      if (!text.empty() && s == 0) {
        text.push_back(' ');
      }
      text.append(span.text);
      if (span.link != 0 && span.width > 0.0f) {
        if (ControlUiElement* link = AddVisiblePart(out, control_ui_kind::kLink, prefix + std::string(span.text),
                                                    SDL_FRect{view.content.x + span.x, top, span.width, row.height},
                                                    view.rect, layout.document->text.Destination(span.link))) {
          link->active = span.link == view.hovered_link;
        }
      }
    }
    ControlUiElement* shown = AddVisiblePart(out, control_ui_kind::kRow, prefix + std::to_string(r),
                                             SDL_FRect{view.rect.x, top, view.rect.w, row.height}, view.rect, text);
    if (shown != nullptr && row.kind == MarkdownRowKind::Image) {
      shown->detail = "image";
      shown->active = r - view.first_row < view.textures.size() && view.textures[r - view.first_row] != nullptr;
    }
  }
  for (const PreparedFrameState::MarkdownCodeActionsPaint& actions : view.code_actions) {
    const std::string block = prefix + "code/" + std::to_string(actions.block) + "/";
    if (ControlUiElement* copy = AddVisiblePart(out, control_ui_kind::kButton, block + "copy", actions.copy, view.rect,
                                                kMarkdownCopyCodeLabel)) {
      copy->enabled = true;
      copy->active = view.hovered_action == MarkdownCodeAction{actions.block, MarkdownCodeActionKind::Copy};
    }
    if (ControlUiElement* paste = AddVisiblePart(out, control_ui_kind::kButton, block + "paste", actions.paste,
                                                 view.rect, kMarkdownPasteCodeLabel)) {
      paste->enabled = view.terminal_ready;
      paste->active = view.hovered_action == MarkdownCodeAction{actions.block, MarkdownCodeActionKind::PasteToTerminal};
    }
  }
}

}
