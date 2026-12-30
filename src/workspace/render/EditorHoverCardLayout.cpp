#include "workspace/render/EditorHoverCardLayout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "editor/DiagnosticsRender.h"
#include "util/StringUtil.h"
#include "workspace/HoverTextWrap.h"
#include "workspace/PopupFrame.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/render/HoverCardLimits.h"
#include "workspace/render/MarkdownHoverCard.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

namespace microide::workspace {

namespace {

constexpr float kEditorHoverPopupMinWidth = 280.0f;
constexpr float kSidePadding = kEditorHoverPopupPadding * 2.0f;

float ClampPopupWidth(float preferred_width, float minimum_width, float max_width) {
  const float clamped_max = std::max(1.0f, std::floor(max_width));
  const float clamped_min = std::min(std::ceil(minimum_width), clamped_max);
  return std::max(clamped_min, std::min(std::ceil(preferred_width), clamped_max));
}

float MaxCardWidth(const HoverCardSpace& space) {
  return PopupMaxWidth(space.code.CharWidth(), space.editor_surface);
}

float ButtonHeight(const HoverCardSpace& space) { return space.ui.LineHeight() + 2.0f * ui::kGapS; }

float FittedTextWidth(const HoverCardSpace& space, std::string_view text) {
  return std::min(MaxCardWidth(space) - kSidePadding, space.ui.MeasureWidth(text));
}

float WrappedTextHeight(const HoverCardSpace& space, std::string_view text, float card_width, std::size_t max_lines) {
  const std::size_t lines =
      text.empty() ? 0
                   : WrapEditorHoverPopupText(space.ui, text, std::max(0.0f, card_width - kSidePadding), max_lines)
                         .size();
  return lines == 0 ? 0.0f
                    : static_cast<float>(lines) * space.ui.LineHeight() +
                          static_cast<float>(lines - 1) * kEditorHoverPopupLineGap;
}

float SectionHeight(float text_height) {
  return text_height > 0.0f ? kEditorHoverPopupSectionGap + text_height : 0.0f;
}

float TwoBlockHeight(const HoverCardSpace& space, std::string_view title, std::string_view content, float card_width) {
  const float title_height = WrappedTextHeight(space, title, card_width, kEditorHoverPopupMaxPluginTitleLines);
  const float content_height = WrappedTextHeight(space, content, card_width, kEditorHoverPopupMaxPluginContentLines);
  return title_height > 0.0f ? title_height + SectionHeight(content_height) : content_height;
}

SDL_FRect PlaceAbove(const HoverCardSpace& space, const SDL_FRect& anchor, float width, float height) {
  return PlacePopup(anchor, width, std::ceil(height), space.editor_surface, PopupSide::Above).rect;
}

SDL_FRect BottomLeftButton(const HoverCardSpace& space, const SDL_FRect& card, float width) {
  const float height = ButtonHeight(space);
  return MakeRect(card.x + kEditorHoverPopupPadding, card.y + card.h - height - kEditorHoverPopupPadding, width,
                  height);
}

SDL_FRect TwoBlockCardRect(const HoverCardSpace& space, const SDL_FRect& anchor, std::string_view title,
                           std::string_view content) {
  const float minimum_width = std::max(FittedTextWidth(space, title), FittedTextWidth(space, content)) + kSidePadding;
  const float card_width =
      ClampPopupWidth(std::max(kEditorHoverPopupMinWidth, minimum_width), minimum_width, MaxCardWidth(space));
  return PlaceAbove(space, anchor, card_width, kSidePadding + TwoBlockHeight(space, title, content, card_width));
}

}

std::vector<std::string> WrapEditorHoverPopupText(const render::TextRenderer& text_renderer, std::string_view text,
                                                  float max_width, std::size_t max_lines) {
  struct WrapMemoEntry {
    std::string text;
    float max_width = 0.0f;
    std::size_t max_lines = 0;
    std::size_t metrics_generation = 0;
    std::vector<std::string> lines;
    bool valid = false;
  };
  static thread_local std::array<WrapMemoEntry, 4> memo;
  static thread_local std::size_t memo_next = 0;

  std::vector<std::string> lines;
  if (max_lines == 0 || max_width <= 0.0f) {
    return lines;
  }

  const std::string_view key_text = text;
  const std::size_t metrics_generation = text_renderer.MetricsGeneration();
  for (const WrapMemoEntry& entry : memo) {
    if (entry.valid && entry.max_width == max_width && entry.max_lines == max_lines &&
        entry.metrics_generation == metrics_generation && entry.text == key_text) {
      return entry.lines;
    }
  }

  const auto remember = [&](std::vector<std::string> wrapped) {
    WrapMemoEntry& slot = memo[memo_next];
    memo_next = (memo_next + 1) % memo.size();
    slot.text.assign(key_text);
    slot.max_width = max_width;
    slot.max_lines = max_lines;
    slot.metrics_generation = metrics_generation;
    slot.lines = std::move(wrapped);
    slot.valid = true;
    return slot.lines;
  };

  if (text.size() > kMaxHoverTextBytes) {
    text = text.substr(0, util::PreviousUtf8Boundary(text, kMaxHoverTextBytes));
  }

  return remember(WrapHoverText(
      text, max_width, max_lines,
      HoverTextMeasure{
          .width = [&](std::string_view t) { return text_renderer.MeasureWidth(t); },
          .truncate =
              [&](std::string_view t, float width) {
                return std::string(text_renderer.TruncateToWidthEphemeralView(t, width));
              },
      }));
}

EditorHoverPopupLayout LayOutBlameHoverPopup(const HoverCardSpace& space, const editor::EditorBlameLine& blame_line) {
  const float copy_width = std::max(84.0f, space.ui.MeasureWidth("Copy SHA") + 2.0f * ui::kGapL);
  const float facts_width =
      std::max({space.ui.MeasureWidth(blame_line.author), space.ui.MeasureWidth(blame_line.date), copy_width});
  const float card_width =
      ClampPopupWidth(std::max(kEditorHoverPopupMinWidth,
                               std::max(facts_width, FittedTextWidth(space, blame_line.summary)) + kSidePadding),
                      facts_width + kSidePadding, MaxCardWidth(space));
  const float facts_height = space.ui.LineHeight() * 2.0f + kEditorHoverPopupLineGap;
  const float summary_height =
      WrappedTextHeight(space, blame_line.summary, card_width, kEditorHoverPopupMaxSummaryLines);
  const SDL_FRect card =
      PlaceAbove(space, blame_line.rect, card_width,
                 kSidePadding + facts_height + SectionHeight(summary_height) + SectionHeight(ButtonHeight(space)));
  return EditorHoverPopupLayout{
      .kind = EditorHoverTarget::Kind::Blame,
      .anchor_rect = blame_line.rect,
      .rect = card,
      .blame_line_index = blame_line.line_index,
      .primary_action_rect = BottomLeftButton(space, card, copy_width),
  };
}

std::optional<EditorHoverPopupLayout> LayOutPluginHoverPopup(const HoverCardSpace& space,
                                                             const EditorHoverTarget& target) {
  if (!target.plugin_hover.has_value()) {
    return std::nullopt;
  }
  SDL_FRect card{};
  if (target.markdown != nullptr) {
    const SDL_FPoint size = MeasureMarkdownHoverCard(*target.markdown, HoverCardFonts{.ui = space.ui, .code = space.code},
                                                     MaxCardWidth(space));
    card = PlaceAbove(space, target.anchor_rect, std::ceil(size.x), size.y);
  } else {
    card = TwoBlockCardRect(space, target.anchor_rect, target.plugin_hover->title, target.plugin_hover->content);
  }
  return EditorHoverPopupLayout{
      .kind = EditorHoverTarget::Kind::Plugin,
      .anchor_rect = target.anchor_rect,
      .rect = card,
      .plugin_hover = target.plugin_hover,
      .markdown = target.markdown,
  };
}

std::optional<EditorHoverPopupLayout> LayOutDebugValueHoverPopup(const HoverCardSpace& space,
                                                                 const EditorHoverTarget& target) {
  if (!target.debug_value.has_value() || (target.debug_value->value.empty() && target.debug_value->type.empty())) {
    return std::nullopt;
  }
  return EditorHoverPopupLayout{
      .kind = EditorHoverTarget::Kind::DebugValue,
      .anchor_rect = target.anchor_rect,
      .rect = TwoBlockCardRect(space, target.anchor_rect, target.debug_value->type, target.debug_value->value),
      .debug_value = target.debug_value,
  };
}

std::optional<EditorHoverPopupLayout> LayOutDiagnosticHoverPopup(const HoverCardSpace& space,
                                                                 const EditorHoverTarget& target) {
  if (!target.diagnostic.has_value()) {
    return std::nullopt;
  }
  const editor::PublishedDiagnostic& diagnostic = *target.diagnostic;
  const std::optional<plugin::PluginHost::HoverResult>& symbol = target.plugin_hover;
  const bool offer_quick_fix = diagnostic.owner == "lsp";
  const float quick_fix_width =
      offer_quick_fix ? std::max(96.0f, space.ui.MeasureWidth("Quick Fix") + 2.0f * ui::kGapL) : 0.0f;
  const float button_row_width =
      offer_quick_fix ? quick_fix_width + kEditorHoverPopupGap + space.ui.MeasureWidth(kQuickFixShortcutHint) : 0.0f;
  const float unwrapped_width =
      std::max(space.ui.MeasureWidth(detail::DiagnosticSeverityLabel(diagnostic.severity)), button_row_width);
  const float symbol_width =
      symbol.has_value() ? std::max(FittedTextWidth(space, symbol->title), FittedTextWidth(space, symbol->content))
                         : 0.0f;
  const float text_width = std::max({unwrapped_width, FittedTextWidth(space, diagnostic.message), symbol_width});
  const float card_width = ClampPopupWidth(std::max(kEditorHoverPopupMinWidth, text_width + kSidePadding),
                                           unwrapped_width + kSidePadding, MaxCardWidth(space));
  const float message_height =
      WrappedTextHeight(space, diagnostic.message, card_width, kEditorHoverPopupMaxDiagnosticLines);
  const float symbol_height =
      symbol.has_value()
          ? kEditorHoverPopupSectionGap + TwoBlockHeight(space, symbol->title, symbol->content, card_width)
          : 0.0f;
  const SDL_FRect card =
      PlaceAbove(space, target.anchor_rect, card_width,
                 kSidePadding + space.ui.LineHeight() + SectionHeight(message_height) + symbol_height +
                     (offer_quick_fix ? SectionHeight(ButtonHeight(space)) : 0.0f));
  return EditorHoverPopupLayout{
      .kind = EditorHoverTarget::Kind::Diagnostic,
      .anchor_rect = target.anchor_rect,
      .rect = card,
      .diagnostic = diagnostic,
      .plugin_hover = symbol,
      .primary_action_rect =
          offer_quick_fix ? std::optional(BottomLeftButton(space, card, quick_fix_width)) : std::nullopt,
  };
}

}
