#include "workspace/control/ControlUiMarkdownView.h"

#include <algorithm>
#include <string>

namespace microide::workspace {

namespace {

SDL_FRect VisiblePart(const SDL_FRect& rect, const SDL_FRect& pane) {
  const float top = std::max(rect.y, pane.y);
  const float bottom = std::min(rect.y + rect.h, pane.y + pane.h);
  return SDL_FRect{rect.x, top, rect.w, std::max(0.0f, bottom - top)};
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
        AddControlUiElement(out, control_ui_kind::kLink, prefix + std::string(span.text),
                            VisiblePart(SDL_FRect{view.content.x + span.x, top, span.width, row.height}, view.rect),
                            std::string(layout.document->text.Destination(span.link)));
        out.back().active = span.link == view.hovered_link;
      }
    }
    AddControlUiElement(out, control_ui_kind::kRow, prefix + std::to_string(r),
                        VisiblePart(SDL_FRect{view.rect.x, top, view.rect.w, row.height}, view.rect), std::move(text));
    if (row.kind == MarkdownRowKind::Image) {
      out.back().detail = "image";
      out.back().active = r - view.first_row < view.textures.size() && view.textures[r - view.first_row] != nullptr;
    }
  }
  for (const PreparedFrameState::MarkdownCodeActionsPaint& actions : view.code_actions) {
    const std::string block = prefix + "code/" + std::to_string(actions.block) + "/";
    AddControlUiElement(out, control_ui_kind::kButton, block + "copy", VisiblePart(actions.copy, view.rect),
                        std::string(kMarkdownCopyCodeLabel));
    out.back().enabled = true;
    out.back().active = view.hovered_action == MarkdownCodeAction{actions.block, MarkdownCodeActionKind::Copy};
    AddControlUiElement(out, control_ui_kind::kButton, block + "paste", VisiblePart(actions.paste, view.rect),
                        std::string(kMarkdownPasteCodeLabel));
    out.back().enabled = view.terminal_ready;
    out.back().active =
        view.hovered_action == MarkdownCodeAction{actions.block, MarkdownCodeActionKind::PasteToTerminal};
  }
}

}
