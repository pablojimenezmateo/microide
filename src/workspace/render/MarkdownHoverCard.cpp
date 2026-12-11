#include "workspace/render/MarkdownHoverCard.h"

#include <algorithm>
#include <string>
#include <vector>

#include "editor/DecoratedTextGridRenderer.h"
#include "workspace/HoverTextWrap.h"
#include "workspace/lsp/HoverPresentation.h"
#include "workspace/render/HoverCardLimits.h"

namespace microide::workspace {

namespace {

struct CardPen {
  const HoverCardFonts& fonts;
  const render::Theme& theme;
  float x = 0.0f;
  float y = 0.0f;
  float width = 0.0f;
  float widest = 0.0f;
  CardPaint* card = nullptr;
  bool wrote_line = false;

  void Gap(float gap) {
    if (wrote_line) {
      y += gap;
    }
  }

  void CodeLine(const MarkdownText& markdown, const MarkdownLine& line) {
    Gap(kEditorHoverPopupLineGap);
    const float right = x + width;
    float cursor = x;
    for (std::uint32_t i = 0; i < line.run_count && cursor < right; ++i) {
      const MarkdownRun& run = markdown.runs[line.first_run + i];
      const std::string_view text = markdown.RunText(run);
      const float run_width = fonts.code.MeasureWidth(text);
      const SDL_Color color = editor::SyntaxTokenColor(theme, run.token, theme.text_primary);
      if (cursor + run_width <= right) {
        if (card != nullptr) {
          card->CodeText(cursor, y, color, text);
        }
        cursor += run_width;
        continue;
      }
      const std::string fitted = fonts.code.TruncateToWidth(text, right - cursor);
      if (card != nullptr) {
        card->CodeText(cursor, y, color, fitted);
      }
      cursor += fonts.code.MeasureWidth(fitted);
      break;
    }
    widest = std::max(widest, cursor - x);
    y += fonts.code.LineHeight();
    wrote_line = true;
  }

  void ProseLine(std::string_view text, SDL_Color color, std::size_t* budget) {
    const HoverTextMeasure measure{
        .width = [&](std::string_view piece) { return fonts.ui.MeasureWidth(piece); },
        .truncate = [&](std::string_view piece, float max) { return fonts.ui.TruncateToWidth(piece, max); },
    };
    for (const std::string& wrapped : WrapHoverText(text, width, *budget, measure)) {
      Gap(kEditorHoverPopupLineGap);
      if (card != nullptr) {
        card->Text(x, y, color, wrapped);
      }
      widest = std::max(widest, fonts.ui.MeasureWidth(wrapped));
      y += fonts.ui.LineHeight();
      wrote_line = true;
      --*budget;
    }
  }
};

void LayOut(CardPen& pen, const HoverPresentation& hover) {
  const std::string_view footer = hover.footer;
  const MarkdownText& markdown = hover.markdown;
  const std::size_t header_count = std::min(hover.header_lines.size(), kEditorHoverPopupMaxHeaderLines);
  for (std::size_t i = 0; i < header_count; ++i) {
    pen.CodeLine(markdown, markdown.lines[hover.header_lines[i]]);
  }
  bool section_open = pen.wrote_line;
  std::size_t budget = kEditorHoverPopupMaxPluginContentLines;
  for (const std::uint32_t index : hover.body_lines) {
    if (budget == 0) {
      break;
    }
    const MarkdownLine& line = markdown.lines[index];
    if (line.kind == MarkdownLineKind::Break) {
      section_open = true;
      continue;
    }
    if (section_open) {
      pen.Gap(kEditorHoverPopupSectionGap - kEditorHoverPopupLineGap);
      section_open = false;
    }
    if (line.kind == MarkdownLineKind::Code) {
      pen.CodeLine(markdown, line);
      --budget;
    } else {
      pen.ProseLine(markdown.LineText(line), pen.theme.text_primary, &budget);
    }
  }
  if (!footer.empty()) {
    pen.Gap(kEditorHoverPopupSectionGap - kEditorHoverPopupLineGap);
    std::size_t footer_budget = 1;
    pen.ProseLine(footer, pen.theme.text_muted, &footer_budget);
  }
}

}

SDL_FPoint MeasureMarkdownHoverCard(const HoverPresentation& hover, const HoverCardFonts& fonts, float max_width) {
  const render::Theme theme{};
  CardPen pen{.fonts = fonts, .theme = theme, .width = std::max(0.0f, max_width - 2.0f * kEditorHoverPopupPadding)};
  LayOut(pen, hover);
  return SDL_FPoint{pen.widest + 2.0f * kEditorHoverPopupPadding, pen.y + 2.0f * kEditorHoverPopupPadding};
}

void LayOutMarkdownHoverCard(const HoverPresentation& hover, const HoverCardFonts& fonts, const render::Theme& theme,
                             const SDL_FRect& rect, CardPaint& card) {
  card.Open(rect, render::CardStyle::Overlay);
  CardPen pen{.fonts = fonts,
              .theme = theme,
              .x = rect.x + kEditorHoverPopupPadding,
              .y = rect.y + kEditorHoverPopupPadding,
              .width = std::max(0.0f, rect.w - 2.0f * kEditorHoverPopupPadding),
              .card = &card};
  LayOut(pen, hover);
}

}
