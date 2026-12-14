#include "workspace/render/MarkdownViewPaint.h"

#include <algorithm>
#include <cmath>
#include <string_view>

#include "editor/DecoratedTextGridRenderer.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

namespace microide::workspace {

using namespace detail;

namespace {

constexpr std::string_view kTooLarge = "This document is too large for the reading view.";

struct Faces {
  const render::TextRenderer& ui;
  const render::TextRenderer& code;
  const render::TextRenderer* heading1;
  const render::TextRenderer* heading2;

  const render::TextRenderer& Of(const MarkdownSpan& span) const {
    const render::TextRenderer& base = span.face == MarkdownFace::Code ? code
                                       : span.face == MarkdownFace::Heading1 && heading1 != nullptr ? *heading1
                                       : span.face == MarkdownFace::Heading2 && heading2 != nullptr ? *heading2
                                                                                                     : ui;
    return base.Face(render::FontStyleFor(span.bold, span.italic));
  }
};

struct RowPen {
  SDL_Renderer* renderer;
  const render::Theme& theme;
  const Faces& faces;
  const PreparedFrameState::MarkdownViewPaint& view;
  float top = 0.0f;
  float x0 = 0.0f;
  float x1 = 0.0f;

  bool Fits(const SDL_FRect& rect) const { return rect.x + rect.w <= x1; }

  void Fill(SDL_FRect rect, SDL_Color color) const {
    rect.w = std::min(rect.w, x1 - rect.x);
    if (rect.w > 0.0f) {
      FillRect(renderer, rect, color);
    }
  }

  void Hairline(SDL_FRect rect, SDL_Color color) const {
    rect.w = std::min(rect.w, x1 - rect.x);
    if (rect.w > 0.0f) {
      render::FillHairline(renderer, rect, color);
    }
  }

  float Text(const render::TextRenderer& face, float x, float y, SDL_Color color, std::string_view text,
             float width) const {
    if (x + width <= x1) {
      face.DrawString(renderer, x, y, color, text);
      return width;
    }
    const std::string_view fitted = face.TruncateToWidthEphemeralView(text, x1 - x);
    if (fitted.empty()) {
      return 0.0f;
    }
    face.DrawString(renderer, x, y, color, fitted);
    return face.MeasureWidth(fitted);
  }
};

SDL_Color SpanColor(const RowPen& pen, const MarkdownRow& row, const MarkdownSpan& span) {
  if (row.dim || row.kind == MarkdownRowKind::Image) {
    return pen.theme.text_muted;
  }
  if (span.link != 0) {
    return pen.theme.accent;
  }
  if (row.kind == MarkdownRowKind::Code || span.style == MarkdownStyle::Code) {
    return editor::SyntaxTokenColor(pen.theme, span.token, pen.theme.text_primary);
  }
  return pen.theme.text_primary;
}

void PaintQuoteBars(const RowPen& pen, const MarkdownRow& row) {
  const MarkdownLayoutMetrics& metrics = pen.view.layout->metrics;
  for (std::uint8_t depth = 0; depth < row.quote_depth; ++depth) {
    const float x = pen.x0 + static_cast<float>(depth) * metrics.quote_indent;
    pen.Fill(SDL_FRect{x, pen.top, ui::kGapXs, row.height}, pen.theme.border);
  }
}

void PaintMarker(const RowPen& pen, const MarkdownRow& row) {
  const MarkdownLayoutMetrics& metrics = pen.view.layout->metrics;
  const float x = pen.x0 + row.marker_x;
  const float line = metrics.ui.line;
  const SDL_Color color = pen.theme.text_secondary;
  switch (row.marker) {
    case MarkdownListMarker::None:
      return;
    case MarkdownListMarker::Bullet: {
      const float size = ui::kGapS + ui::kGapXs;
      const SDL_FRect dot{std::floor(x + metrics.ui.cell), std::floor(pen.top + (line - size) * 0.5f), size, size};
      if (pen.Fits(dot)) {
        FillRect(pen.renderer, dot, color);
      }
      return;
    }
    case MarkdownListMarker::Ordered:
      (void)pen.Text(pen.faces.ui, x, pen.top, color, pen.view.layout->MarkerText(row),
                     pen.faces.ui.MeasureWidth(pen.view.layout->MarkerText(row)));
      return;
    case MarkdownListMarker::TaskOpen:
    case MarkdownListMarker::TaskDone: {
      const float size = std::floor(line * 0.6f);
      const SDL_FRect box{std::floor(x + metrics.ui.cell * 0.5f), std::floor(pen.top + (line - size) * 0.5f), size, size};
      if (!pen.Fits(box)) {
        return;
      }
      if (row.marker == MarkdownListMarker::TaskDone) {
        FillRect(pen.renderer, box, pen.theme.accent);
        render::GlyphPen check(pen.renderer, pen.theme.surface_background);
        check.Line(box.x + size * 0.2f, box.y + size * 0.5f, box.x + size * 0.42f, box.y + size * 0.72f);
        check.Line(box.x + size * 0.42f, box.y + size * 0.72f, box.x + size * 0.8f, box.y + size * 0.28f);
      } else {
        OutlineRect(pen.renderer, box, color);
      }
      return;
    }
  }
}

void PaintTableLines(const RowPen& pen, const MarkdownRow& row) {
  const MarkdownLayout& layout = *pen.view.layout;
  const float left = pen.x0 + layout.edges[row.first_edge];
  const float right = pen.x0 + layout.edges[row.first_edge + row.edge_count - 1];
  if (row.table_header) {
    pen.Fill(SDL_FRect{left, pen.top, right - left, row.height}, pen.theme.chrome_background);
  }
  for (std::uint32_t e = 0; e < row.edge_count; ++e) {
    pen.Fill(SDL_FRect{pen.x0 + layout.edges[row.first_edge + e], pen.top, 1.0f, row.height}, pen.theme.border);
  }
  if (row.rule_above) {
    pen.Hairline(SDL_FRect{left, pen.top, right - left, 1.0f}, pen.theme.border);
  }
  if (row.rule_below) {
    pen.Hairline(SDL_FRect{left, pen.top + row.height - 1.0f, right - left, 1.0f}, pen.theme.border);
  }
}

void PaintSpans(const RowPen& pen, const MarkdownRow& row) {
  const MarkdownLayout& layout = *pen.view.layout;
  for (std::uint32_t s = 0; s < row.span_count; ++s) {
    const MarkdownSpan& span = layout.spans[row.first_span + s];
    if (span.blank) {
      continue;
    }
    const render::TextRenderer& face = pen.faces.Of(span);
    const float y = pen.top + std::floor((row.height - face.LineHeight()) * 0.5f);
    const float x = pen.x0 + span.x;
    if (x >= pen.x1) {
      continue;
    }
    const SDL_Color color = SpanColor(pen, row, span);
    if (span.style == MarkdownStyle::Code && row.kind != MarkdownRowKind::Code) {
      pen.Fill(SDL_FRect{x, pen.top, span.width, row.height}, pen.theme.surface_raised);
    }
    const float drawn = pen.Text(face, x, y, color, span.text, span.width);
    if (span.strike) {
      pen.Hairline(SDL_FRect{x, std::floor(y + face.LineHeight() * 0.5f), drawn, 1.0f}, color);
    }
    if (span.link != 0 && span.link == pen.view.hovered_link) {
      pen.Hairline(SDL_FRect{x, y + face.LineHeight() - 1.0f, drawn, 1.0f}, color);
    }
  }
}

void PaintImage(const RowPen& pen, const MarkdownRow& row, SDL_Texture* texture) {
  SDL_FRect box{pen.x0 + row.left, pen.top, row.image_width, row.image_height};
  if (pen.Fits(box)) {
    render::DrawTexture(pen.renderer, texture, nullptr, box);
    return;
  }
  const float shown = pen.x1 - box.x;
  float texture_width = 0.0f;
  float texture_height = 0.0f;
  if (shown <= 0.0f || box.w <= 0.0f || !SDL_GetTextureSize(texture, &texture_width, &texture_height)) {
    return;
  }
  const SDL_FRect source{0.0f, 0.0f, texture_width * shown / box.w, texture_height};
  box.w = shown;
  render::DrawTexture(pen.renderer, texture, &source, box);
}

void PaintRow(const RowPen& pen, const MarkdownRow& row, SDL_Texture* texture) {
  switch (row.kind) {
    case MarkdownRowKind::TooLarge:
      (void)pen.Text(pen.faces.ui, pen.x0, pen.top, pen.theme.text_primary, kTooLarge,
                     pen.faces.ui.MeasureWidth(kTooLarge));
      return;
    case MarkdownRowKind::Rule:
      pen.Hairline(SDL_FRect{pen.x0 + row.left, std::floor(pen.top + row.height * 0.5f), row.right - row.left, 1.0f},
                   pen.theme.border);
      PaintQuoteBars(pen, row);
      return;
    case MarkdownRowKind::CodeActions:
    case MarkdownRowKind::Code:
      pen.Fill(SDL_FRect{pen.x0 + row.left, pen.top, row.right - row.left, row.height}, pen.theme.surface_raised);
      break;
    case MarkdownRowKind::Image:
      if (texture != nullptr) {
        PaintQuoteBars(pen, row);
        PaintImage(pen, row, texture);
        return;
      }
      break;
    case MarkdownRowKind::Text:
      break;
  }
  PaintQuoteBars(pen, row);
  PaintMarker(pen, row);
  if (row.edge_count > 0) {
    PaintTableLines(pen, row);
  }
  PaintSpans(pen, row);
}

void PaintCodeActions(const RowPen& pen, std::size_t row) {
  for (const PreparedFrameState::MarkdownCodeActionsPaint& actions : pen.view.code_actions) {
    if (actions.row != row) {
      continue;
    }
    const bool on_block = pen.view.hovered_action.block == actions.block;
    DrawTextAction(pen.faces.ui, pen.renderer, pen.theme, actions.copy, kMarkdownCopyCodeLabel,
                   TextActionState{.enabled = true,
                                   .hovered = on_block && pen.view.hovered_action.kind == MarkdownCodeActionKind::Copy});
    DrawTextAction(pen.faces.ui, pen.renderer, pen.theme, actions.paste, kMarkdownPasteCodeLabel,
                   TextActionState{.enabled = pen.view.terminal_ready,
                                   .hovered = on_block && pen.view.hovered_action.kind ==
                                                              MarkdownCodeActionKind::PasteToTerminal});
    return;
  }
}

void PaintView(SDL_Renderer* renderer, const PreparedFrameState::MarkdownViewPaint& view, const render::Theme& theme,
               const Faces& faces) {
  const render::PaintElement pane(renderer, view.rect, "markdown-view", theme.surface_background);
  if (view.layout == nullptr) {
    return;
  }
  RowPen pen{.renderer = renderer,
             .theme = theme,
             .faces = faces,
             .view = view,
             .x0 = view.content.x,
             .x1 = view.content.x + view.content.w};
  for (std::size_t r = view.first_row; r < view.end_row && r < view.layout->rows.size(); ++r) {
    const MarkdownRow& row = view.layout->rows[r];
    pen.top = view.content.y + row.y - view.scroll;
    const render::PaintElement element(renderer, SDL_FRect{view.rect.x, pen.top, view.rect.w, row.height},
                                       "markdown-view-row");
    PaintRow(pen, row, r - view.first_row < view.textures.size() ? view.textures[r - view.first_row] : nullptr);
    if (row.kind == MarkdownRowKind::CodeActions) {
      PaintCodeActions(pen, r);
    }
  }
}

}

void PaintMarkdownViews(SDL_Renderer* renderer,
                        const std::array<PreparedFrameState::MarkdownViewPaint, kMaxEditorGroups>& views,
                        const render::Theme& theme, const render::TextRenderer& ui, const render::TextRenderer& code) {
  for (const PreparedFrameState::MarkdownViewPaint& view : views) {
    if (!view.shown) {
      continue;
    }
    const Faces faces{.ui = ui, .code = code, .heading1 = view.heading1, .heading2 = view.heading2};
    PaintView(renderer, view, theme, faces);
  }
}

}
