#include "workspace/render/SignatureHelpCard.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include "util/StringUtil.h"
#include "workspace/HoverTextWrap.h"
#include "workspace/assist/SignatureHelpView.h"
#include "workspace/render/HoverCardLimits.h"

namespace microide::workspace {

namespace {

struct ByteRange {
  std::size_t begin = 0;
  std::size_t end = 0;
};

std::size_t BreakBefore(std::string_view label, std::size_t begin, std::size_t limit) {
  for (std::size_t at = limit; at > begin; --at) {
    const char previous = label[at - 1];
    if (previous == '(' || (previous == ' ' && at >= begin + 2 && label[at - 2] == ',')) {
      return at;
    }
  }
  std::size_t at = limit;
  while (at > begin + 1 && util::IsUtf8ContinuationByte(static_cast<unsigned char>(label[at]))) {
    --at;
  }
  return at;
}

struct LineRuns {
  std::string_view before;
  std::string_view active;
  std::string_view after;
};

LineRuns SplitAtActive(const SignatureHelpView& view, ByteRange line) {
  const std::string_view label = view.label;
  const std::size_t active_begin = std::clamp(view.active_begin, line.begin, line.end);
  const std::size_t active_end = std::clamp(view.active_end, active_begin, line.end);
  return LineRuns{.before = label.substr(line.begin, active_begin - line.begin),
                  .active = label.substr(active_begin, active_end - active_begin),
                  .after = label.substr(active_end, line.end - active_end)};
}

const render::TextRenderer& BoldCode(const HoverCardFonts& fonts) { return fonts.code.Face(render::FontStyle::Bold); }

float LineWidth(const SignatureHelpView& view, const HoverCardFonts& fonts, ByteRange line) {
  const LineRuns runs = SplitAtActive(view, line);
  return fonts.code.MeasureWidth(runs.before) + BoldCode(fonts).MeasureWidth(runs.active) +
         fonts.code.MeasureWidth(runs.after);
}

std::vector<ByteRange> SignatureLines(const SignatureHelpView& view, const HoverCardFonts& fonts, float width) {
  const std::string_view label = view.label;
  std::vector<ByteRange> lines;
  std::size_t begin = 0;
  while (begin < label.size() && lines.size() < kSignatureHelpMaxSignatureLines) {
    std::size_t fit = begin;
    while (fit < label.size() && LineWidth(view, fonts, ByteRange{begin, fit + 1}) <= width) {
      ++fit;
    }
    const std::size_t end = fit >= label.size() ? label.size() : BreakBefore(label, begin, std::max(fit, begin + 1));
    lines.push_back(ByteRange{begin, end});
    begin = end;
  }
  return lines;
}

std::vector<std::string> DocLines(std::string_view documentation, const render::TextRenderer& ui, float width) {
  const HoverTextMeasure measure{
      .width = [&](std::string_view piece) { return ui.MeasureWidth(piece); },
      .truncate = [&](std::string_view piece, float max) { return ui.TruncateToWidth(piece, max); },
  };
  return WrapHoverText(documentation, width, kSignatureHelpMaxDocLines, measure);
}

float PositionSlot(const SignatureHelpView& view, const render::TextRenderer& ui) {
  return view.position.empty() ? 0.0f : ui.MeasureWidth(view.position) + kEditorHoverPopupSectionGap;
}

struct Pen {
  const SignatureHelpView& view;
  const HoverCardFonts& fonts;
  float text_width = 0.0f;
  float widest = 0.0f;
  float height = 0.0f;
  std::vector<ByteRange> signature;
  std::vector<std::string> documentation;

  Pen(const SignatureHelpView& signature_view, const HoverCardFonts& card_fonts, float max_text_width)
      : view(signature_view), fonts(card_fonts) {
    const float position_slot = PositionSlot(view, fonts.ui);
    text_width = std::max(1.0f, max_text_width - position_slot);
    signature = SignatureLines(view, fonts, text_width);
    documentation = DocLines(view.documentation, fonts.ui, max_text_width);
    for (const ByteRange& line : signature) {
      widest = std::max(widest, LineWidth(view, fonts, line) + position_slot);
    }
    for (const std::string& line : documentation) {
      widest = std::max(widest, fonts.ui.MeasureWidth(line));
    }
    height = static_cast<float>(signature.size()) * fonts.code.LineHeight() +
             static_cast<float>(signature.size() > 0 ? signature.size() - 1 : 0) * kEditorHoverPopupLineGap;
    if (!documentation.empty()) {
      height += kEditorHoverPopupSectionGap + static_cast<float>(documentation.size()) * fonts.ui.LineHeight() +
                static_cast<float>(documentation.size() - 1) * kEditorHoverPopupLineGap;
    }
  }
};

void SignatureLine(const SignatureHelpView& view, const HoverCardFonts& fonts, const render::Theme& theme,
                   ByteRange line, float x, float y, CardPaint& card) {
  const auto [before, active, after] = SplitAtActive(view, line);
  float cursor = x;
  if (!before.empty()) {
    card.CodeText(cursor, y, theme.text_primary, before);
    cursor += fonts.code.MeasureWidth(before);
  }
  if (!active.empty()) {
    const float active_width = BoldCode(fonts).MeasureWidth(active);
    card.CodeText(cursor, y, theme.text_primary, active, CardFont::CodeBold);
    card.FillHairline(SDL_FRect{cursor, y + fonts.code.LineHeight() - 1.0f, active_width, 1.0f}, theme.text_primary);
    cursor += active_width;
  }
  if (!after.empty()) {
    card.CodeText(cursor, y, theme.text_primary, after);
  }
}

}

SDL_FPoint MeasureSignatureHelpCard(const SignatureHelpView& view, const HoverCardFonts& fonts, float max_width) {
  const float padding = 2.0f * kEditorHoverPopupPadding;
  const Pen pen(view, fonts, std::max(1.0f, max_width - padding));
  return SDL_FPoint{std::min(max_width, pen.widest + padding), pen.height + padding};
}

void LayOutSignatureHelpCard(const SignatureHelpView& view, const HoverCardFonts& fonts, const render::Theme& theme,
                             const SDL_FRect& rect, CardPaint& card) {
  card.Open(rect, render::CardStyle::Overlay);
  const float x = rect.x + kEditorHoverPopupPadding;
  const float bottom = rect.y + rect.h - kEditorHoverPopupPadding;
  const Pen pen(view, fonts, std::max(1.0f, rect.w - 2.0f * kEditorHoverPopupPadding));
  float y = rect.y + kEditorHoverPopupPadding;
  for (std::size_t i = 0; i < pen.signature.size() && y + fonts.code.LineHeight() <= bottom; ++i) {
    SignatureLine(view, fonts, theme, pen.signature[i], x, y, card);
    if (i == 0 && !view.position.empty()) {
      card.Text(rect.x + rect.w - kEditorHoverPopupPadding - fonts.ui.MeasureWidth(view.position), y,
                theme.text_muted, view.position);
    }
    y += fonts.code.LineHeight() + kEditorHoverPopupLineGap;
  }
  y += kEditorHoverPopupSectionGap - kEditorHoverPopupLineGap;
  for (const std::string& line : pen.documentation) {
    if (y + fonts.ui.LineHeight() > bottom) {
      break;
    }
    card.Text(x, y, theme.text_secondary, line);
    y += fonts.ui.LineHeight() + kEditorHoverPopupLineGap;
  }
}

}
